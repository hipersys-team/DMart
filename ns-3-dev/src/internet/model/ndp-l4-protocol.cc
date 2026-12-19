/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-l4-protocol.h"

#include "ipv4-end-point-demux.h"
#include "ipv4-end-point.h"
#include "loopback-net-device.h"
#include "ndp-socket-factory.h"
#include "ndp-socket.h"

#include "ns3/abort.h"
#include "ns3/assert.h"
#include "ns3/boolean.h"
#include "ns3/double.h"
#include "ns3/ipv4-route.h"
#include "ns3/ipv4.h"
#include "ns3/log.h"
#include "ns3/net-device.h"
#include "ns3/node.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"
#include "ns3/uinteger.h"

#include <algorithm>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NdpL4Protocol");

NS_OBJECT_ENSURE_REGISTERED(NdpL4Protocol);

/* Not standardized. Homa (198) and ExpressPass (199) already occupy the
 * neighboring numbers in this tree. */
const uint8_t NdpL4Protocol::PROT_NUMBER = 200;

TypeId
NdpL4Protocol::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpL4Protocol")
            .SetParent<IpL4Protocol>()
            .SetGroupName("Internet")
            .AddConstructor<NdpL4Protocol>()
            .AddAttribute("InitialWindowBytes",
                          "Bytes a new flow sends blind at start, with no handshake, "
                          "before falling back to PULL-driven sending (Sec 3.2: 'a full "
                          "window of data ... in the first RTT of a connection'). "
                          "Default is sized so the paper's own 135KB incast worked "
                          "example (Sec 3.2.4/Fig. 4) goes out entirely in one burst, "
                          "matching what the paper describes for that scenario.",
                          UintegerValue(150000),
                          MakeUintegerAccessor(&NdpL4Protocol::m_initialWindowBytes),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("PullWireSize",
                          "Nominal wire size (bytes) assumed for PULL/ACK/NACK packets "
                          "when pacing PULL emission (paper uses 64B headers).",
                          UintegerValue(64),
                          MakeUintegerAccessor(&NdpL4Protocol::m_pullWireSize),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("ReceiverLinkRate",
                          "This node's downlink capacity, used to pace outgoing PULLs so "
                          "the DATA they elicit arrives at line rate (Sec 3.2).",
                          DataRateValue(DataRate("10Gbps")),
                          MakeDataRateAccessor(&NdpL4Protocol::m_receiverLinkRate),
                          MakeDataRateChecker())
            .AddAttribute("RetransmitTimeout",
                          "Fixed per-segment RTO fallback (no backoff), for the case where "
                          "a NACK itself is dropped by an overflowing control band (v1 "
                          "doesn't implement the paper's return-to-sender optimization for "
                          "that case -- see NdpSendSession::ArmRto). Paper Sec 3.2.4: with "
                          "an NDP switch queue bounding worst-case RTT to ~400us, 'the "
                          "maximum RTO could safely be as low as 1ms'.",
                          TimeValue(MilliSeconds(1)),
                          MakeTimeAccessor(&NdpL4Protocol::m_retransmitTimeout),
                          MakeTimeChecker(MicroSeconds(0)))
            .AddAttribute("MinJitter",
                          "Lower bound of the multiplicative jitter applied to PULL "
                          "inter-send spacing, so pulls to many senders don't synchronize.",
                          DoubleValue(-0.05),
                          MakeDoubleAccessor(&NdpL4Protocol::m_minJitter),
                          MakeDoubleChecker<double>())
            .AddAttribute("MaxJitter",
                          "Upper bound of the multiplicative jitter applied to PULL "
                          "inter-send spacing.",
                          DoubleValue(0.05),
                          MakeDoubleAccessor(&NdpL4Protocol::m_maxJitter),
                          MakeDoubleChecker<double>())
            .AddAttribute("PrioritizePullQueue",
                          "If true, service the shared pull queue in strict "
                          "shortest-remaining-bytes-first order (SRPT/pFabric-style "
                          "priority, per Sec 3.1's 'strict prioritization when a flow "
                          "has higher priority' and the paper's straggler-prioritization "
                          "goal), instead of the paper's other default mode, plain fair "
                          "(round-robin) servicing. Defaults to false so existing "
                          "fair-queue behavior is unchanged unless explicitly enabled.",
                          BooleanValue(false),
                          MakeBooleanAccessor(&NdpL4Protocol::m_prioritizePullQueue),
                          MakeBooleanChecker())
            .AddTraceSource("FlowBegin",
                            "Trace source indicating a flow has been handed to the "
                            "NdpL4Protocol layer by the sender application.",
                            MakeTraceSourceAccessor(&NdpL4Protocol::m_flowBeginTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("FlowFinish",
                            "Trace source indicating a flow has been fully delivered to "
                            "the receiver application.",
                            MakeTraceSourceAccessor(&NdpL4Protocol::m_flowFinishTrace),
                            "ns3::Packet::TracedCallback");
    return tid;
}

NdpL4Protocol::NdpL4Protocol()
    : m_endPoints(new Ipv4EndPointDemux()),
      m_mtu(0),
      m_nextFlowId(0)
{
    NS_LOG_FUNCTION(this);
    m_jitterRng = CreateObject<UniformRandomVariable>();
}

NdpL4Protocol::~NdpL4Protocol()
{
    NS_LOG_FUNCTION(this);
}

void
NdpL4Protocol::SetNode(Ptr<Node> node)
{
    NS_LOG_FUNCTION(this << node);

    m_node = node;

    NS_ABORT_MSG_UNLESS(m_node->GetNDevices() > 0,
                        "NdpL4Protocol requires the node to have at least one NetDevice.");

    for (uint32_t i = 0; i < m_node->GetNDevices(); i++)
    {
        Ptr<NetDevice> device = m_node->GetDevice(i);
        if (DynamicCast<LoopbackNetDevice>(device))
        {
            continue;
        }
        if (device->GetMtu() > 0)
        {
            m_mtu = device->GetMtu();
            break;
        }
    }
    NS_ABORT_MSG_UNLESS(m_mtu > 0,
                        "NdpL4Protocol could not find a NetDevice with a positive MTU on node "
                            << m_node->GetId());
}

Ptr<Node>
NdpL4Protocol::GetNode() const
{
    return m_node;
}

int
NdpL4Protocol::GetProtocolNumber() const
{
    return PROT_NUMBER;
}

uint32_t
NdpL4Protocol::GetMaxSegmentSize() const
{
    Ipv4Header iph;
    NdpHeader nph;
    uint32_t overhead = iph.GetSerializedSize() + nph.GetSerializedSize();
    uint32_t seg = (m_mtu > overhead) ? (m_mtu - overhead) : 1;
    return std::min(seg, 1436u);
}

uint32_t
NdpL4Protocol::GetInitialWindowBytes() const
{
    return m_initialWindowBytes;
}

uint32_t
NdpL4Protocol::GetPullWireSize() const
{
    return m_pullWireSize;
}

DataRate
NdpL4Protocol::GetReceiverLinkRate() const
{
    return m_receiverLinkRate;
}

Time
NdpL4Protocol::GetRetransmitTimeout() const
{
    return m_retransmitTimeout;
}

double
NdpL4Protocol::SampleJitter() const
{
    return m_jitterRng->GetValue(m_minJitter, m_maxJitter);
}

void
NdpL4Protocol::NotifyNewAggregate()
{
    NS_LOG_FUNCTION(this);
    Ptr<Node> node = this->GetObject<Node>();
    Ptr<Ipv4> ipv4 = this->GetObject<Ipv4>();

    NS_ASSERT_MSG(ipv4, "Ndp L4 Protocol supports only IPv4.");

    if (!m_node)
    {
        if (node && ipv4)
        {
            this->SetNode(node);
            Ptr<NdpSocketFactory> ndpFactory = CreateObject<NdpSocketFactory>();
            ndpFactory->SetNdp(this);
            node->AggregateObject(ndpFactory);

            NS_ASSERT(m_mtu);
        }
    }

    if (ipv4 && m_downTarget.IsNull())
    {
        ipv4->Insert(this);
        this->SetDownTarget(MakeCallback(&Ipv4::Send, ipv4));
    }
    IpL4Protocol::NotifyNewAggregate();
}

void
NdpL4Protocol::DoDispose()
{
    NS_LOG_FUNCTION(this);
    for (auto& socket : m_sockets)
    {
        socket = nullptr;
    }
    m_sockets.clear();
    m_sendSessions.clear();
    m_recvSessions.clear();
    m_pullQueue.clear();

    if (m_endPoints)
    {
        delete m_endPoints;
        m_endPoints = nullptr;
    }

    m_node = nullptr;
    m_downTarget.Nullify();
    IpL4Protocol::DoDispose();
}

Ptr<Socket>
NdpL4Protocol::CreateSocket()
{
    NS_LOG_FUNCTION(this);
    Ptr<NdpSocket> socket = CreateObject<NdpSocket>();
    socket->SetNode(m_node);
    socket->SetNdp(this);
    m_sockets.push_back(socket);
    return socket;
}

Ipv4EndPoint*
NdpL4Protocol::Allocate()
{
    return m_endPoints->Allocate();
}

Ipv4EndPoint*
NdpL4Protocol::Allocate(Ipv4Address address)
{
    return m_endPoints->Allocate(address);
}

Ipv4EndPoint*
NdpL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, uint16_t port)
{
    return m_endPoints->Allocate(boundNetDevice, port);
}

Ipv4EndPoint*
NdpL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, Ipv4Address address, uint16_t port)
{
    return m_endPoints->Allocate(boundNetDevice, address, port);
}

Ipv4EndPoint*
NdpL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice,
                       Ipv4Address localAddress,
                       uint16_t localPort,
                       Ipv4Address peerAddress,
                       uint16_t peerPort)
{
    return m_endPoints->Allocate(boundNetDevice, localAddress, localPort, peerAddress, peerPort);
}

void
NdpL4Protocol::DeAllocate(Ipv4EndPoint* endPoint)
{
    m_endPoints->DeAllocate(endPoint);
}

uint16_t
NdpL4Protocol::AllocateFlowId()
{
    do
    {
        m_nextFlowId++;
        if (m_nextFlowId == 0)
        {
            m_nextFlowId = 1;
        }
    } while (m_sendSessions.count(m_nextFlowId) > 0);
    return m_nextFlowId;
}

void
NdpL4Protocol::Send(Ptr<Packet> message,
                   Ipv4Address saddr,
                   Ipv4Address daddr,
                   uint16_t sport,
                   uint16_t dport)
{
    NS_LOG_FUNCTION(this << message << saddr << daddr << sport << dport);

    uint32_t totalBytes = message->GetSize();
    uint16_t flowId = AllocateFlowId();

    Ptr<NdpSendSession> session =
        CreateObject<NdpSendSession>(saddr, daddr, sport, dport, flowId, totalBytes, this);
    m_sendSessions[flowId] = session;
    session->Start();

    m_flowBeginTrace(message, saddr, daddr, sport, dport, (int)flowId);
}

void
NdpL4Protocol::SendDown(Ptr<Packet> packet, Ipv4Address saddr, Ipv4Address daddr)
{
    m_downTarget(packet, saddr, daddr, PROT_NUMBER, nullptr);
}

void
NdpL4Protocol::ClearSendSession(uint16_t flowId)
{
    m_sendSessions.erase(flowId);
}

uint64_t
NdpL4Protocol::MakeRecvSessionKey(Ipv4Address senderAddr, uint16_t senderPort, uint16_t flowId)
{
    return (static_cast<uint64_t>(senderAddr.Get()) << 32) |
           (static_cast<uint64_t>(senderPort) << 16) | static_cast<uint64_t>(flowId);
}

void
NdpL4Protocol::ClearRecvSession(uint64_t key)
{
    m_recvSessions.erase(key);
}

void
NdpL4Protocol::EnqueuePull(Ptr<NdpRecvSession> session)
{
    bool wasEmpty = m_pullQueue.empty();
    m_pullQueue.push_back(session);
    if (wasEmpty && m_pullPacerEvent.IsExpired())
    {
        PullPacerTick();
    }
}

void
NdpL4Protocol::PullPacerTick()
{
    // Entries of sessions that completed while queued are discarded
    // without consuming a pacing slot: their owed pulls die with them
    // (the receiver stops pulling a finished flow).
    while (!m_pullQueue.empty())
    {
        auto chosen = m_pullQueue.begin();
        if (m_prioritizePullQueue)
        {
            // Strict priority: always service whichever queued session has
            // the fewest bytes left to receive (SRPT/pFabric-style), not
            // insertion order. The queue is small (at most one entry per
            // active inbound flow on this node), so a linear scan for the
            // minimum is cheap.
            for (auto it = std::next(m_pullQueue.begin()); it != m_pullQueue.end(); ++it)
            {
                if ((*it)->GetRemainingBytes() < (*chosen)->GetRemainingBytes())
                {
                    chosen = it;
                }
            }
        }
        Ptr<NdpRecvSession> session = *chosen;
        m_pullQueue.erase(chosen);

        if (session->IsComplete())
        {
            session->AbandonQueuedPulls();
            continue;
        }

        // One pull per pacing slot. If the session still has owed credit
        // (multiple packets arrived since it was last serviced), it goes to
        // the back of the queue -- round-robin across flows, approximating
        // the paper's FIFO-of-individual-pulls, with NO credit ever lost.
        if (session->ServiceOnePull())
        {
            m_pullQueue.push_back(session);
        }

        double rateBps = std::max(m_receiverLinkRate.GetBitRate() / 8.0, 1.0);
        // Paced so the DATA packet each pull elicits arrives at line rate
        // (Sec 3.2): the elicited segment occupies MSS plus NDP/IPv4/PPP
        // framing bytes on the wire -- NOT the pull packet's own (tiny)
        // wire size, which would authorize data at many times the
        // sustainable rate.
        double gapSeconds = (GetMaxSegmentSize() + DATA_WIRE_OVERHEAD) / rateBps;
        double jitter = SampleJitter();
        gapSeconds = std::max(gapSeconds * (1.0 + jitter), 0.0);

        m_pullPacerEvent =
            Simulator::Schedule(Seconds(gapSeconds), &NdpL4Protocol::PullPacerTick, this);
        return;
    }
    // Queue drained; idle until EnqueuePull() re-arms us.
}

IpL4Protocol::RxStatus
NdpL4Protocol::Receive(Ptr<Packet> packet, const Ipv4Header& header, Ptr<Ipv4Interface> interface)
{
    NS_LOG_FUNCTION(this << packet << header << interface);

    NS_ASSERT(header.GetProtocol() == PROT_NUMBER);

    Ptr<Packet> cp = packet->Copy();

    NdpHeader ndpHeader;
    cp->RemoveHeader(ndpHeader);

    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 ndpHeader.GetDstPort(),
                                                                 header.GetSource(),
                                                                 ndpHeader.GetSrcPort(),
                                                                 interface);
    if (endPoints.empty())
    {
        NS_LOG_LOGIC("RX_ENDPOINT_UNREACH");
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    uint8_t rxFlag = ndpHeader.GetFlags();
    uint16_t flowId = ndpHeader.GetFlowId();
    uint64_t recvKey = MakeRecvSessionKey(header.GetSource(), ndpHeader.GetSrcPort(), flowId);

    if (rxFlag & NdpHeader::DATA)
    {
        auto it = m_recvSessions.find(recvKey);
        if (it == m_recvSessions.end())
        {
            // First arrival for this flow -- DATA/TRIMMED both carry
            // totalBytes, so whichever arrives first can create the
            // session (the "SYN, whichever arrives first" robustness
            // property, without a dedicated flag; see ndp-header.h).
            Ptr<NdpRecvSession> session = CreateObject<NdpRecvSession>(header.GetSource(),
                                                                       ndpHeader.GetSrcPort(),
                                                                       header.GetDestination(),
                                                                       ndpHeader.GetDstPort(),
                                                                       flowId,
                                                                       ndpHeader.GetTotalBytes(),
                                                                       header,
                                                                       interface,
                                                                       this);
            m_recvSessions[recvKey] = session;
            it = m_recvSessions.find(recvKey);
        }

        if (rxFlag & NdpHeader::TRIMMED)
        {
            it->second->RecvTrimmed(header, ndpHeader);
        }
        else
        {
            it->second->RecvData(cp, header, ndpHeader);
        }
    }
    else if (rxFlag & NdpHeader::ACK)
    {
        auto it = m_sendSessions.find(flowId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == ndpHeader.GetSrcPort())
        {
            it->second->RecvAck(ndpHeader.GetSeqNo());
        }
    }
    else if (rxFlag & NdpHeader::NACK)
    {
        auto it = m_sendSessions.find(flowId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == ndpHeader.GetSrcPort())
        {
            it->second->RecvNack(ndpHeader.GetSeqNo());
        }
    }
    else if (rxFlag & NdpHeader::PULL)
    {
        auto it = m_sendSessions.find(flowId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == ndpHeader.GetSrcPort())
        {
            it->second->RecvPull(ndpHeader.GetPullCounter());
        }
    }
    else if (rxFlag & NdpHeader::RETURNED)
    {
        // The switch spoofs the receiver's address as the source when
        // bouncing a header back (Sec 3.2.4: "swap the sender and
        // receiver's addresses"), so this still matches GetPeerAddress()
        // even though it physically arrived from a third party.
        auto it = m_sendSessions.find(flowId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == ndpHeader.GetSrcPort())
        {
            it->second->RecvReturned(ndpHeader.GetSeqNo());
        }
    }
    else
    {
        NS_LOG_ERROR("NdpL4Protocol received an unknown packet type: "
                     << NdpHeader::FlagsToString(rxFlag));
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    return IpL4Protocol::RX_OK;
}

IpL4Protocol::RxStatus
NdpL4Protocol::Receive(Ptr<Packet> packet, const Ipv6Header& header, Ptr<Ipv6Interface> interface)
{
    NS_FATAL_ERROR_CONT("NdpL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return IpL4Protocol::RX_ENDPOINT_UNREACH;
}

void
NdpL4Protocol::ForwardUp(Ptr<Packet> completeMsg,
                        const Ipv4Header& header,
                        uint16_t sport,
                        uint16_t dport,
                        uint16_t flowId,
                        Ptr<Ipv4Interface> incomingInterface)
{
    NS_LOG_FUNCTION(this << completeMsg << header << sport << incomingInterface);

    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 dport,
                                                                 header.GetSource(),
                                                                 sport,
                                                                 incomingInterface);

    NS_ASSERT_MSG(!endPoints.empty(),
                  "NdpL4Protocol was able to find an endpoint when the flow started, but now "
                  "it couldn't");

    for (auto endPoint = endPoints.begin(); endPoint != endPoints.end(); endPoint++)
    {
        (*endPoint)->ForwardUp(completeMsg, header, sport, incomingInterface);
    }

    m_flowFinishTrace(completeMsg, header.GetSource(), header.GetDestination(), sport, dport,
                      (int)flowId);
}

void
NdpL4Protocol::ReceiveIcmp(Ipv4Address icmpSource,
                          uint8_t icmpTtl,
                          uint8_t icmpType,
                          uint8_t icmpCode,
                          uint32_t icmpInfo,
                          Ipv4Address payloadSource,
                          Ipv4Address payloadDestination,
                          const uint8_t payload[8])
{
    uint16_t src = (payload[0] << 8) | payload[1];
    uint16_t dst = (payload[2] << 8) | payload[3];

    Ipv4EndPoint* endPoint = m_endPoints->SimpleLookup(payloadSource, src, payloadDestination, dst);
    if (endPoint)
    {
        endPoint->ForwardIcmp(icmpSource, icmpTtl, icmpType, icmpCode, icmpInfo);
    }
}

void
NdpL4Protocol::SetDownTarget(IpL4Protocol::DownTargetCallback callback)
{
    m_downTarget = callback;
}

void
NdpL4Protocol::SetDownTarget6(IpL4Protocol::DownTargetCallback6 callback)
{
    NS_FATAL_ERROR("NdpL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
}

IpL4Protocol::DownTargetCallback
NdpL4Protocol::GetDownTarget() const
{
    return m_downTarget;
}

IpL4Protocol::DownTargetCallback6
NdpL4Protocol::GetDownTarget6() const
{
    NS_FATAL_ERROR("NdpL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return m_downTarget6;
}

/******************************************************************************/

TypeId
NdpSendSession::GetTypeId()
{
    static TypeId tid = TypeId("ns3::NdpSendSession").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

NdpSendSession::NdpSendSession(Ipv4Address saddr,
                               Ipv4Address daddr,
                               uint16_t sport,
                               uint16_t dport,
                               uint16_t flowId,
                               uint32_t totalBytes,
                               Ptr<NdpL4Protocol> ndp)
    : m_saddr(saddr),
      m_daddr(daddr),
      m_sport(sport),
      m_dport(dport),
      m_flowId(flowId),
      m_ndp(ndp),
      m_totalBytes(totalBytes),
      m_nextNewByte(0),
      m_lastPullCounterSeen(0)
{
}

NdpSendSession::~NdpSendSession()
{
}

uint16_t
NdpSendSession::GetFlowId() const
{
    return m_flowId;
}

Ipv4Address
NdpSendSession::GetPeerAddress() const
{
    return m_daddr;
}

uint16_t
NdpSendSession::GetPeerPort() const
{
    return m_dport;
}

void
NdpSendSession::SendDataPacket(uint32_t seqNo, uint32_t chunk)
{
    NdpHeader h;
    h.SetSrcPort(m_sport);
    h.SetDstPort(m_dport);
    h.SetFlowId(m_flowId);
    h.SetFlags(NdpHeader::DATA);
    h.SetSeqNo(seqNo);
    h.SetTotalBytes(m_totalBytes);
    h.SetPayloadSize(chunk);

    Ptr<Packet> p = Create<Packet>(chunk);
    p->AddHeader(h);
    m_ndp->SendDown(p, m_saddr, m_daddr);

    ArmRto(seqNo);
}

void
NdpSendSession::ArmRto(uint32_t seqNo)
{
    auto it = m_rtoTimers.find(seqNo);
    if (it != m_rtoTimers.end())
    {
        Simulator::Cancel(it->second);
    }
    m_rtoTimers[seqNo] =
        Simulator::Schedule(m_ndp->GetRetransmitTimeout(), &NdpSendSession::HandleRto, this, seqNo);
}

void
NdpSendSession::CancelRto(uint32_t seqNo)
{
    auto it = m_rtoTimers.find(seqNo);
    if (it != m_rtoTimers.end())
    {
        Simulator::Cancel(it->second);
        m_rtoTimers.erase(it);
    }
}

void
NdpSendSession::HandleRto(uint32_t seqNo)
{
    // Still outstanding (neither ACKed nor NACKed) after a full RTO: resend
    // unsolicited, bypassing the normal pull-gated path, exactly as the
    // paper describes for RTO-triggered retransmissions.
    m_rtoTimers.erase(seqNo);
    uint32_t remaining = m_totalBytes - seqNo;
    uint32_t chunk = std::min(remaining, m_ndp->GetMaxSegmentSize());
    SendDataPacket(seqNo, chunk);
}

void
NdpSendSession::SendOneNewSegment()
{
    uint32_t remaining = m_totalBytes - m_nextNewByte;
    uint32_t maxSeg = m_ndp->GetMaxSegmentSize();
    uint32_t chunk = std::min(remaining, maxSeg);
    SendDataPacket(m_nextNewByte, chunk);
    m_nextNewByte += chunk;
}

void
NdpSendSession::Start()
{
    uint32_t windowBytes = std::min(m_totalBytes, m_ndp->GetInitialWindowBytes());
    while (m_nextNewByte < windowBytes)
    {
        uint32_t seqNo = m_nextNewByte;
        SendOneNewSegment();
        m_firstWindowStatus[seqNo] = FirstWindowOutcome::UNKNOWN;
    }
}

void
NdpSendSession::MarkFirstWindowOutcome(uint32_t seqNo, FirstWindowOutcome outcome)
{
    auto it = m_firstWindowStatus.find(seqNo);
    if (it != m_firstWindowStatus.end())
    {
        it->second = outcome;
    }
}

bool
NdpSendSession::AllOtherFirstWindowPacketsReturned(uint32_t excludeSeqNo) const
{
    for (const auto& [seqNo, outcome] : m_firstWindowStatus)
    {
        if (seqNo == excludeSeqNo)
        {
            continue;
        }
        if (outcome != FirstWindowOutcome::RETURNED)
        {
            return false;
        }
    }
    return true;
}

void
NdpSendSession::RecvAck(uint32_t seqNo)
{
    CancelRto(seqNo);
    MarkFirstWindowOutcome(seqNo, FirstWindowOutcome::NORMAL);

    // A stray NACK+ACK race could have queued this seqNo for retransmit
    // just before the original arrived after all; drop it defensively.
    auto it = std::find(m_retransmitQueue.begin(), m_retransmitQueue.end(), seqNo);
    if (it != m_retransmitQueue.end())
    {
        m_retransmitQueue.erase(it);
    }
}

void
NdpSendSession::RecvNack(uint32_t seqNo)
{
    CancelRto(seqNo); // the NACK itself is proof of life; no need for the RTO too
    MarkFirstWindowOutcome(seqNo, FirstWindowOutcome::NORMAL);

    if (std::find(m_retransmitQueue.begin(), m_retransmitQueue.end(), seqNo) ==
        m_retransmitQueue.end())
    {
        m_retransmitQueue.push_back(seqNo);
    }
}

void
NdpSendSession::RecvReturned(uint32_t seqNo)
{
    CancelRto(seqNo); // this is an even fresher signal than the RTO backstop

    // Sec 3.2.4, in full: "NDP only resends if it is not expecting more
    // PULLs -- i.e. there are no packets ACKed or NACKed but not yet
    // pulled, OR if all other packets from the first window were also
    // returned." The first clause alone (retransmit queue empty) isn't a
    // reliable echo guard on a small/fast topology: a return-to-sender
    // bounce can get back to the sender *before* its other regular NACKs
    // have had time to arrive, making the queue look empty when it's
    // really just early, and every sender in the incast reaching that
    // same false-empty conclusion at once recreates exactly the echo this
    // rule exists to prevent. The second clause is the paper's actual
    // escape hatch for that: only pile on regardless of the queue if it's
    // now clear NOTHING from this flow's first window is getting through
    // normally.
    bool noOtherPendingPulls = m_retransmitQueue.empty();
    bool totalFirstWindowCollapse = AllOtherFirstWindowPacketsReturned(seqNo);
    MarkFirstWindowOutcome(seqNo, FirstWindowOutcome::RETURNED);

    if (noOtherPendingPulls || totalFirstWindowCollapse)
    {
        uint32_t remaining = m_totalBytes - seqNo;
        uint32_t chunk = std::min(remaining, m_ndp->GetMaxSegmentSize());
        SendDataPacket(seqNo, chunk);
        return;
    }

    // Otherwise: piling on an unsolicited resend now would just add to
    // the incast. Queue it like a NACK instead, "keeping the pull-clock
    // going" (Sec 3.2.4).
    if (std::find(m_retransmitQueue.begin(), m_retransmitQueue.end(), seqNo) ==
        m_retransmitQueue.end())
    {
        m_retransmitQueue.push_back(seqNo);
    }
}

void
NdpSendSession::RecvPull(uint32_t pullCounter)
{
    if (pullCounter <= m_lastPullCounterSeen)
    {
        // Stale/duplicate PULL that arrived out of order (e.g. reordered by
        // ECMP packet spraying, which sprays PULLs across paths just like
        // any other packet). Its credit is already accounted for by a
        // counter we've already processed; treating it as new credit would
        // double-grant, and subtracting against a counter we've already
        // passed would underflow this unsigned delta to ~4 billion.
        return;
    }

    uint32_t delta = pullCounter - m_lastPullCounterSeen;
    m_lastPullCounterSeen = pullCounter;

    for (uint32_t i = 0; i < delta; ++i)
    {
        if (!m_retransmitQueue.empty())
        {
            uint32_t seqNo = m_retransmitQueue.front();
            m_retransmitQueue.pop_front();
            uint32_t remaining = m_totalBytes - seqNo;
            uint32_t chunk = std::min(remaining, m_ndp->GetMaxSegmentSize());
            SendDataPacket(seqNo, chunk);
        }
        else if (m_nextNewByte < m_totalBytes)
        {
            SendOneNewSegment();
        }
        // else: nothing left to send: this pull credit is wasted, which the
        // paper explicitly tolerates (Sec 7: "short flows cause credits to
        // be wasted").
    }
}

/******************************************************************************/

TypeId
NdpRecvSession::GetTypeId()
{
    static TypeId tid = TypeId("ns3::NdpRecvSession").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

NdpRecvSession::NdpRecvSession(Ipv4Address senderAddr,
                               uint16_t senderPort,
                               Ipv4Address receiverAddr,
                               uint16_t receiverPort,
                               uint16_t flowId,
                               uint32_t totalBytes,
                               const Ipv4Header& firstHeader,
                               Ptr<Ipv4Interface> iface,
                               Ptr<NdpL4Protocol> ndp)
    : m_senderAddr(senderAddr),
      m_senderPort(senderPort),
      m_receiverAddr(receiverAddr),
      m_receiverPort(receiverPort),
      m_flowId(flowId),
      m_firstIpv4Header(firstHeader),
      m_iface(iface),
      m_ndp(ndp),
      m_totalBytes(totalBytes),
      m_pullCounter(0),
      m_dataRecvNext(0),
      m_uniqueBytesReceived(0),
      m_forwardedUp(false),
      m_pullsOwed(0),
      m_inPullQueue(false),
      m_winRecvBytes(0),
      m_lastBwSampleTime(Simulator::Now()),
      m_bw(1.0),
      m_minBw(1.0)
{
}

NdpRecvSession::~NdpRecvSession()
{
}

uint16_t
NdpRecvSession::GetFlowId() const
{
    return m_flowId;
}

uint32_t
NdpRecvSession::GetRemainingBytes() const
{
    // Pull priority must reflect bytes actually missing, not just the
    // contiguous prefix. If an early segment is trimmed while later DATA is
    // buffered, m_dataRecvNext remains at the hole and would make an
    // almost-complete flow look artificially large to the SRPT pull queue.
    return m_totalBytes - m_uniqueBytesReceived;
}

void
NdpRecvSession::SendAck(uint32_t seqNo)
{
    NdpHeader h;
    h.SetSrcPort(m_receiverPort);
    h.SetDstPort(m_senderPort);
    h.SetFlowId(m_flowId);
    h.SetFlags(NdpHeader::ACK);
    h.SetSeqNo(seqNo);
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    SocketIpTosTag tosTag;
    tosTag.SetTos(NDP_CONTROL_TOS);
    p->ReplacePacketTag(tosTag);
    m_ndp->SendDown(p, m_receiverAddr, m_senderAddr);
}

void
NdpRecvSession::SendNack(uint32_t seqNo)
{
    NdpHeader h;
    h.SetSrcPort(m_receiverPort);
    h.SetDstPort(m_senderPort);
    h.SetFlowId(m_flowId);
    h.SetFlags(NdpHeader::NACK);
    h.SetSeqNo(seqNo);
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    SocketIpTosTag tosTag;
    tosTag.SetTos(NDP_CONTROL_TOS);
    p->ReplacePacketTag(tosTag);
    m_ndp->SendDown(p, m_receiverAddr, m_senderAddr);
}

void
NdpRecvSession::SendPull()
{
    m_pullCounter++;

    NdpHeader h;
    h.SetSrcPort(m_receiverPort);
    h.SetDstPort(m_senderPort);
    h.SetFlowId(m_flowId);
    h.SetFlags(NdpHeader::PULL);
    h.SetPullCounter(m_pullCounter);
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    SocketIpTosTag tosTag;
    tosTag.SetTos(NDP_CONTROL_TOS);
    p->ReplacePacketTag(tosTag);
    m_ndp->SendDown(p, m_receiverAddr, m_senderAddr);
}

void
NdpRecvSession::RequestPull()
{
    if (m_forwardedUp)
    {
        return; // finished flows owe nothing; late duplicates earn no pulls
    }
    // One owed pull per arrival, ALWAYS counted (Sec 3.2: one pull queued
    // per received packet). The session object itself sits in the shared
    // queue at most once; the pacer re-queues it while credit remains.
    m_pullsOwed++;
    if (!m_inPullQueue)
    {
        m_inPullQueue = true;
        m_ndp->EnqueuePull(Ptr<NdpRecvSession>(this));
    }
    ArmRepullTimer();
}

bool
NdpRecvSession::ServiceOnePull()
{
    NS_ASSERT_MSG(m_pullsOwed > 0, "pacer serviced a session with no owed pulls");
    SendPull();
    m_pullsOwed--;
    if (m_pullsOwed == 0)
    {
        m_inPullQueue = false;
        return false;
    }
    return true;
}

bool
NdpRecvSession::IsComplete() const
{
    return m_forwardedUp;
}

void
NdpRecvSession::AbandonQueuedPulls()
{
    m_pullsOwed = 0;
    m_inPullQueue = false;
}

void
NdpRecvSession::ArmRepullTimer()
{
    Simulator::Cancel(m_repullEvent);
    if (m_forwardedUp)
    {
        return;
    }
    m_repullEvent = Simulator::Schedule(m_ndp->GetRetransmitTimeout(),
                                        &NdpRecvSession::HandleRepullTimeout,
                                        Ptr<NdpRecvSession>(this));
}

void
NdpRecvSession::HandleRepullTimeout()
{
    if (m_forwardedUp)
    {
        return;
    }
    // A full RetransmitTimeout with no arrivals on an incomplete flow: the
    // pull clock has died (e.g. the flow's last PULL was dropped from a
    // full control band -- the sender's RTO doesn't cover that case since
    // the NACK already canceled it). Regenerate one credit to restart the
    // clock; RequestPull() re-arms this timer.
    RequestPull();
}

void
NdpRecvSession::RecvData(Ptr<Packet> packet, const Ipv4Header& ipv4Header, const NdpHeader& ndpHeader)
{
    uint32_t seqNo = ndpHeader.GetSeqNo();
    uint32_t payloadSize = ndpHeader.GetPayloadSize();

    SendAck(seqNo);

    if (seqNo >= m_dataRecvNext)
    {
        if (seqNo == m_dataRecvNext)
        {
            m_uniqueBytesReceived = static_cast<uint32_t>(
                std::min<uint64_t>(m_totalBytes,
                                   static_cast<uint64_t>(m_uniqueBytesReceived) + payloadSize));
            m_winRecvBytes += payloadSize;
            m_dataRecvNext += payloadSize;

            auto it = m_recvBuffer.find(m_dataRecvNext);
            while (it != m_recvBuffer.end())
            {
                uint32_t bufferedSize = it->second->GetSize();
                m_recvBuffer.erase(it);
                m_dataRecvNext += bufferedSize;
                it = m_recvBuffer.find(m_dataRecvNext);
            }
        }
        else
        {
            // Count a segment only on its first arrival; retransmitted
            // out-of-order duplicates must not inflate achieved bandwidth.
            bool inserted = m_recvBuffer.emplace(seqNo, packet).second;
            if (inserted)
            {
                m_uniqueBytesReceived = static_cast<uint32_t>(
                    std::min<uint64_t>(m_totalBytes,
                                       static_cast<uint64_t>(m_uniqueBytesReceived) + payloadSize));
                m_winRecvBytes += payloadSize;
            }
        }
    }
    // seqNo < m_dataRecvNext: duplicate (e.g. a retransmit that raced with
    // the original arriving out of order); already have it, ACK is enough.

    // Include this arrival before sampling so the measured interval contains
    // all bytes actually delivered during it.
    AdvanceBandwidthSamples();
    RequestPull();
    TryForwardUp();
}

void
NdpRecvSession::RecvTrimmed(const Ipv4Header& ipv4Header, const NdpHeader& ndpHeader)
{
    SendNack(ndpHeader.GetSeqNo());
    RequestPull();
}

void
NdpRecvSession::TryForwardUp()
{
    if (m_forwardedUp || m_dataRecvNext < m_totalBytes)
    {
        return;
    }
    m_forwardedUp = true;
    Simulator::Cancel(m_repullEvent);

    Ptr<Packet> completeMsg = Create<Packet>(m_totalBytes);
    completeMsg->AddPacketTag(NdpMinBwTag(m_minBw));
    m_ndp->ForwardUp(completeMsg, m_firstIpv4Header, m_senderPort, m_receiverPort, m_flowId, m_iface);
    // 'this' may now be destroyed.
    m_ndp->ClearRecvSession(NdpL4Protocol::MakeRecvSessionKey(m_senderAddr, m_senderPort, m_flowId));
}

void
NdpRecvSession::AdvanceBandwidthSamples()
{
    Time now = Simulator::Now();
    const Time sampleInterval = MicroSeconds(10);
    Time elapsed = now - m_lastBwSampleTime;
    double linkBps = static_cast<double>(m_ndp->GetReceiverLinkRate().GetBitRate());
    if (elapsed >= sampleInterval)
    {
        // Replay the gap as consecutive 10us EWMA windows at the gap's mean
        // rate, matching the timer-driven TCP sampler. A single step over the
        // whole gap would forgive genuine starvation (one 0.1-weight sample
        // for an arbitrarily long stall); per-window replay decays through
        // it, while the mean rate avoids manufacturing artificial dips when
        // data/pull events are merely sparse. k equal-sample EWMA steps
        // converge monotonically, so the closed form below also yields the
        // trajectory minimum at its endpoint.
        uint64_t k = static_cast<uint64_t>(elapsed.GetMicroSeconds() / 10);
        double mean = (linkBps > 0.0)
                          ? (m_winRecvBytes * 8.0) /
                                (linkBps * (k * sampleInterval).GetSeconds())
                          : 0.0;
        double decay = std::pow(0.9, static_cast<double>(k));
        m_bw = decay * m_bw + (1.0 - decay) * mean;
        m_minBw = std::min(m_minBw, m_bw);
        m_winRecvBytes = 0;
        m_lastBwSampleTime += k * sampleInterval;
    }
}

} // namespace ns3
