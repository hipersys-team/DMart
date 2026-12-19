/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-l4-protocol.h"

#include "ipv4-end-point-demux.h"
#include "ipv4-end-point.h"
#include "loopback-net-device.h"
#include "xpass-socket-factory.h"
#include "xpass-socket.h"

#include "ns3/abort.h"
#include "ns3/assert.h"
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

NS_LOG_COMPONENT_DEFINE("XPassL4Protocol");

NS_OBJECT_ENSURE_REGISTERED(XPassL4Protocol);

/* The protocol is not standardized. Homa already occupies 198 in this tree. */
const uint8_t XPassL4Protocol::PROT_NUMBER = 199;

// CREDIT packets are tagged XPASS_CREDIT_TOS (defined in xpass-header.h) so
// XPassQueueDisc can classify them without parsing the transport header,
// giving them the small, token-bucket-gated queue while everything else
// (CREDIT_REQUEST/DATA/CREDIT_STOP/NACK) rides the plain strict-priority
// data queue untagged (TOS 0).

TypeId
XPassL4Protocol::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassL4Protocol")
            .SetParent<IpL4Protocol>()
            .SetGroupName("Internet")
            .AddConstructor<XPassL4Protocol>()
            .AddAttribute("MaxCreditRate",
                          "Ceiling on the credit-issue rate, in CREDIT-packet wire bytes/sec; "
                          "also the rate a switch-side XPassQueueDisc's credit token bucket "
                          "should refill at. Must be scaled to the credit-to-data wire-size "
                          "ratio, i.e. linkRate * creditSize / (creditSize + dataWireSize), so "
                          "that the DATA triggered by the credits exactly fills the link. The "
                          "default is the reference's value for a 10Gbps link "
                          "(64734895 B/s = 10Gbps * 84/1622).",
                          DataRateValue(DataRate(uint64_t{64734895} * 8)),
                          MakeDataRateAccessor(&XPassL4Protocol::m_maxCreditRate),
                          MakeDataRateChecker())
            .AddAttribute("InitialRateAlpha",
                          "alpha_: fraction of MaxCreditRate used as the initial credit rate "
                          "for a new flow (scaled down for flows below SmallFlowThresholdBytes).",
                          DoubleValue(0.5),
                          MakeDoubleAccessor(&XPassL4Protocol::m_alpha),
                          MakeDoubleChecker<double>(0.0, 1.0))
            .AddAttribute("WInit",
                          "w_ initial value, reset at the start of every flow "
                          "(reference default: 0.5).",
                          DoubleValue(0.5),
                          MakeDoubleAccessor(&XPassL4Protocol::m_wInit),
                          MakeDoubleChecker<double>(0.0))
            .AddAttribute("MinW",
                          "min_w_: floor for w_ after a congestion event.",
                          DoubleValue(0.01),
                          MakeDoubleAccessor(&XPassL4Protocol::m_minW),
                          MakeDoubleChecker<double>(0.0))
            .AddAttribute("TargetLossScaling",
                          "Scales the target loss-rate threshold in credit_feedback_control() "
                          "(reference default: 0.125).",
                          DoubleValue(0.125),
                          MakeDoubleAccessor(&XPassL4Protocol::m_targetLossScaling),
                          MakeDoubleChecker<double>(0.0))
            .AddAttribute("CreditPacketSize",
                          "Nominal on-wire size of a CREDIT packet in bytes, including all "
                          "headers and framing (reference default: 84). The credit's payload "
                          "is sized so that the wire size matches this value.",
                          UintegerValue(84),
                          MakeUintegerAccessor(&XPassL4Protocol::m_creditPacketSize),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("RetransmitTimeout",
                          "retransmit_timeout_: fixed timeout for both sender- and "
                          "receiver-side retransmission (no exponential backoff).",
                          TimeValue(MilliSeconds(100)),
                          MakeTimeAccessor(&XPassL4Protocol::m_retransmitTimeout),
                          MakeTimeChecker(MicroSeconds(0)))
            .AddAttribute("CreditStopTimeout",
                          "default_credit_stop_timeout_: CLOSE_WAIT rearm timeout fallback.",
                          TimeValue(MilliSeconds(2)),
                          MakeTimeAccessor(&XPassL4Protocol::m_creditStopTimeout),
                          MakeTimeChecker(MicroSeconds(0)))
            .AddAttribute("SmallFlowThresholdBytes",
                          "Flows smaller than this get a proportionally reduced initial "
                          "credit rate (reference default: 40 bytes).",
                          UintegerValue(40),
                          MakeUintegerAccessor(&XPassL4Protocol::m_smallFlowThresholdBytes),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("MinJitter",
                          "min_jitter_: lower bound of the multiplicative jitter applied to "
                          "the inter-credit spacing, to avoid synchronization across flows.",
                          DoubleValue(-0.1),
                          MakeDoubleAccessor(&XPassL4Protocol::m_minJitter),
                          MakeDoubleChecker<double>())
            .AddAttribute("MaxJitter",
                          "max_jitter_: upper bound of the multiplicative jitter applied to "
                          "the inter-credit spacing.",
                          DoubleValue(0.1),
                          MakeDoubleAccessor(&XPassL4Protocol::m_maxJitter),
                          MakeDoubleChecker<double>())
            .AddTraceSource("FlowBegin",
                            "Trace source indicating a flow has been handed to the "
                            "XPassL4Protocol layer by the sender application.",
                            MakeTraceSourceAccessor(&XPassL4Protocol::m_flowBeginTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("FlowFinish",
                            "Trace source indicating a flow has been fully delivered to the "
                            "receiver application.",
                            MakeTraceSourceAccessor(&XPassL4Protocol::m_flowFinishTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("CreditRate",
                            "Trace source indicating the credit rate of a flow has been "
                            "recomputed by credit_feedback_control().",
                            MakeTraceSourceAccessor(&XPassL4Protocol::m_creditRateTrace),
                            "ns3::XPassL4Protocol::CreditRateTracedCallback");
    return tid;
}

XPassL4Protocol::XPassL4Protocol()
    : m_endPoints(new Ipv4EndPointDemux()),
      m_mtu(0),
      m_nextTxMsgId(0)
{
    NS_LOG_FUNCTION(this);
    m_jitterRng = CreateObject<UniformRandomVariable>();
}

XPassL4Protocol::~XPassL4Protocol()
{
    NS_LOG_FUNCTION(this);
}

void
XPassL4Protocol::SetNode(Ptr<Node> node)
{
    NS_LOG_FUNCTION(this << node);

    m_node = node;

    NS_ABORT_MSG_UNLESS(m_node->GetNDevices() > 0,
                        "XPassL4Protocol requires the node to have at least one NetDevice.");

    for (uint32_t i = 0; i < m_node->GetNDevices(); i++)
    {
        Ptr<NetDevice> device = m_node->GetDevice(i);
        // Skip the loopback (MTU 65535): depending on installation order it
        // can be device 0, and sizing DATA segments to it causes IP
        // fragmentation on the real links.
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
                        "XPassL4Protocol could not find a NetDevice with a positive MTU on node "
                            << m_node->GetId());
}

Ptr<Node>
XPassL4Protocol::GetNode() const
{
    return m_node;
}

int
XPassL4Protocol::GetProtocolNumber() const
{
    return PROT_NUMBER;
}

DataRate
XPassL4Protocol::GetMaxCreditRate() const
{
    return m_maxCreditRate;
}

double
XPassL4Protocol::GetInitialRateAlpha() const
{
    return m_alpha;
}

double
XPassL4Protocol::GetWInit() const
{
    return m_wInit;
}

double
XPassL4Protocol::GetMinW() const
{
    return m_minW;
}

double
XPassL4Protocol::GetTargetLossScaling() const
{
    return m_targetLossScaling;
}

uint32_t
XPassL4Protocol::GetCreditPacketSize() const
{
    return m_creditPacketSize;
}

Time
XPassL4Protocol::GetRetransmitTimeout() const
{
    return m_retransmitTimeout;
}

Time
XPassL4Protocol::GetCreditStopTimeout() const
{
    return m_creditStopTimeout;
}

uint32_t
XPassL4Protocol::GetSmallFlowThresholdBytes() const
{
    return m_smallFlowThresholdBytes;
}

uint32_t
XPassL4Protocol::GetMaxSegmentSize() const
{
    Ipv4Header iph;
    XPassHeader xph;
    uint32_t overhead = iph.GetSerializedSize() + xph.GetSerializedSize();
    uint32_t seg = (m_mtu > overhead) ? (m_mtu - overhead) : 1;
    // Clamp to the TCP segment size so the wire-format accounting matches
    // the TCP baselines (same reasoning as HomaL4Protocol::MAX_PAYLOAD_BYTES)
    return std::min(seg, 1436u);
}

double
XPassL4Protocol::SampleJitter() const
{
    return m_jitterRng->GetValue(m_minJitter, m_maxJitter);
}

void
XPassL4Protocol::NotifyNewAggregate()
{
    NS_LOG_FUNCTION(this);
    Ptr<Node> node = this->GetObject<Node>();
    Ptr<Ipv4> ipv4 = this->GetObject<Ipv4>();

    NS_ASSERT_MSG(ipv4, "XPass L4 Protocol supports only IPv4.");

    if (!m_node)
    {
        if (node && ipv4)
        {
            this->SetNode(node);
            Ptr<XPassSocketFactory> xpassFactory = CreateObject<XPassSocketFactory>();
            xpassFactory->SetXPass(this);
            node->AggregateObject(xpassFactory);

            NS_ASSERT(m_mtu);
            NS_ASSERT(m_retransmitTimeout != Time(0));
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
XPassL4Protocol::DoDispose()
{
    NS_LOG_FUNCTION(this);
    for (auto& socket : m_sockets)
    {
        socket = nullptr;
    }
    m_sockets.clear();
    m_sendSessions.clear();
    m_recvSessions.clear();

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
XPassL4Protocol::CreateSocket()
{
    NS_LOG_FUNCTION(this);
    Ptr<XPassSocket> socket = CreateObject<XPassSocket>();
    socket->SetNode(m_node);
    socket->SetXPass(this);
    m_sockets.push_back(socket);
    return socket;
}

Ipv4EndPoint*
XPassL4Protocol::Allocate()
{
    NS_LOG_FUNCTION(this);
    return m_endPoints->Allocate();
}

Ipv4EndPoint*
XPassL4Protocol::Allocate(Ipv4Address address)
{
    NS_LOG_FUNCTION(this << address);
    return m_endPoints->Allocate(address);
}

Ipv4EndPoint*
XPassL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, uint16_t port)
{
    NS_LOG_FUNCTION(this << boundNetDevice << port);
    return m_endPoints->Allocate(boundNetDevice, port);
}

Ipv4EndPoint*
XPassL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, Ipv4Address address, uint16_t port)
{
    NS_LOG_FUNCTION(this << boundNetDevice << address << port);
    return m_endPoints->Allocate(boundNetDevice, address, port);
}

Ipv4EndPoint*
XPassL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice,
                         Ipv4Address localAddress,
                         uint16_t localPort,
                         Ipv4Address peerAddress,
                         uint16_t peerPort)
{
    NS_LOG_FUNCTION(this << boundNetDevice << localAddress << localPort << peerAddress
                         << peerPort);
    return m_endPoints->Allocate(boundNetDevice, localAddress, localPort, peerAddress, peerPort);
}

void
XPassL4Protocol::DeAllocate(Ipv4EndPoint* endPoint)
{
    NS_LOG_FUNCTION(this << endPoint);
    m_endPoints->DeAllocate(endPoint);
}

uint16_t
XPassL4Protocol::AllocateTxMsgId()
{
    do
    {
        m_nextTxMsgId++;
        if (m_nextTxMsgId == 0)
        {
            m_nextTxMsgId = 1; // reserve 0 as "unused"
        }
    } while (m_sendSessions.count(m_nextTxMsgId) > 0);
    return m_nextTxMsgId;
}

void
XPassL4Protocol::Send(Ptr<Packet> message,
                     Ipv4Address saddr,
                     Ipv4Address daddr,
                     uint16_t sport,
                     uint16_t dport)
{
    NS_LOG_FUNCTION(this << message << saddr << daddr << sport << dport);

    uint32_t totalBytes = message->GetSize();
    uint16_t txMsgId = AllocateTxMsgId();

    Ptr<XPassSendSession> session =
        CreateObject<XPassSendSession>(saddr, daddr, sport, dport, txMsgId, totalBytes, this);
    m_sendSessions[txMsgId] = session;
    session->Start();

    m_flowBeginTrace(message, saddr, daddr, sport, dport, (int)txMsgId);
}

void
XPassL4Protocol::SendDown(Ptr<Packet> packet, Ipv4Address saddr, Ipv4Address daddr)
{
    NS_LOG_FUNCTION(this << packet << saddr << daddr);
    m_downTarget(packet, saddr, daddr, PROT_NUMBER, nullptr);
}

void
XPassL4Protocol::ClearSendSession(uint16_t txMsgId)
{
    m_sendSessions.erase(txMsgId);
}

uint64_t
XPassL4Protocol::MakeRecvSessionKey(Ipv4Address senderAddr, uint16_t senderPort, uint16_t txMsgId)
{
    return (static_cast<uint64_t>(senderAddr.Get()) << 32) |
           (static_cast<uint64_t>(senderPort) << 16) | static_cast<uint64_t>(txMsgId);
}

void
XPassL4Protocol::ClearRecvSession(uint64_t key)
{
    m_recvSessions.erase(key);
}

void
XPassL4Protocol::FireCreditRateTrace(uint16_t txMsgId, double rateBytesPerSec)
{
    m_creditRateTrace(txMsgId, rateBytesPerSec);
}

IpL4Protocol::RxStatus
XPassL4Protocol::Receive(Ptr<Packet> packet, const Ipv4Header& header, Ptr<Ipv4Interface> interface)
{
    NS_LOG_FUNCTION(this << packet << header << interface);

    NS_ASSERT(header.GetProtocol() == PROT_NUMBER);

    Ptr<Packet> cp = packet->Copy();

    XPassHeader xpassHeader;
    cp->RemoveHeader(xpassHeader);
    NS_ASSERT_MSG(cp->GetSize() == xpassHeader.GetPayloadSize(),
                  "XPassL4Protocol (" << this
                                      << ") received a packet whose payload size doesn't match "
                                         "the XPass header field!");

    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 xpassHeader.GetDstPort(),
                                                                 header.GetSource(),
                                                                 xpassHeader.GetSrcPort(),
                                                                 interface);
    if (endPoints.empty())
    {
        NS_LOG_LOGIC("RX_ENDPOINT_UNREACH");
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    uint8_t rxFlag = xpassHeader.GetFlags();
    uint16_t txMsgId = xpassHeader.GetTxMsgId();

    // Receiver-side sessions must be keyed by the data sender's identity as
    // well: txMsgIds are sender-local counters and collide across senders.
    uint64_t recvKey = MakeRecvSessionKey(header.GetSource(), xpassHeader.GetSrcPort(), txMsgId);

    if (rxFlag & XPassHeader::Flags_t::CREDIT_REQUEST)
    {
        auto it = m_recvSessions.find(recvKey);
        if (it == m_recvSessions.end())
        {
            Ptr<XPassRecvSession> session =
                CreateObject<XPassRecvSession>(header.GetSource(),
                                               xpassHeader.GetSrcPort(),
                                               header.GetDestination(),
                                               xpassHeader.GetDstPort(),
                                               txMsgId,
                                               xpassHeader.GetSendBufferRemaining(),
                                               header,
                                               interface,
                                               this);
            m_recvSessions[recvKey] = session;
            session->Start();
        }
        else
        {
            // A repeated CREDIT_REQUEST for a live session means the sender
            // rewound after we had already seen its CREDIT_STOP (a tail-drop
            // NACK raced with the stop). Resume issuing credits, or the two
            // endpoints deadlock waiting on each other.
            it->second->RestartCredits();
        }
    }
    else if (rxFlag & XPassHeader::Flags_t::CREDIT)
    {
        // CREDIT/NACK travel receiver -> sender; sender-side sessions are keyed
        // by the locally-allocated txMsgId, but verify the packet really comes
        // from this session's peer before acting on it.
        auto it = m_sendSessions.find(txMsgId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == xpassHeader.GetSrcPort())
        {
            it->second->RecvCredit(header, xpassHeader);
        }
        else
        {
            NS_LOG_DEBUG("CREDIT for unknown/closed txMsgId " << txMsgId << "; dropping.");
        }
    }
    else if (rxFlag & XPassHeader::Flags_t::DATA)
    {
        auto it = m_recvSessions.find(recvKey);
        if (it != m_recvSessions.end())
        {
            it->second->RecvData(cp, header, xpassHeader);
        }
        else
        {
            NS_LOG_DEBUG("DATA for unknown/closed txMsgId " << txMsgId << "; dropping.");
        }
    }
    else if (rxFlag & XPassHeader::Flags_t::CREDIT_STOP)
    {
        auto it = m_recvSessions.find(recvKey);
        if (it != m_recvSessions.end())
        {
            it->second->RecvCreditStop(header, xpassHeader);
        }
        else
        {
            NS_LOG_DEBUG("CREDIT_STOP for unknown/closed txMsgId " << txMsgId << "; dropping.");
        }
    }
    else if (rxFlag & XPassHeader::Flags_t::NACK)
    {
        auto it = m_sendSessions.find(txMsgId);
        if (it != m_sendSessions.end() && it->second->GetPeerAddress() == header.GetSource() &&
            it->second->GetPeerPort() == xpassHeader.GetSrcPort())
        {
            it->second->RecvNack(header, xpassHeader);
        }
        else
        {
            NS_LOG_DEBUG("NACK for unknown/closed txMsgId " << txMsgId << "; dropping.");
        }
    }
    else
    {
        NS_LOG_ERROR("ERROR: XPassL4Protocol received an unknown type of a packet: "
                     << XPassHeader::FlagsToString(rxFlag));
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    return IpL4Protocol::RX_OK;
}

IpL4Protocol::RxStatus
XPassL4Protocol::Receive(Ptr<Packet> packet, const Ipv6Header& header, Ptr<Ipv6Interface> interface)
{
    NS_FATAL_ERROR_CONT("XPassL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return IpL4Protocol::RX_ENDPOINT_UNREACH;
}

void
XPassL4Protocol::ForwardUp(Ptr<Packet> completeMsg,
                          const Ipv4Header& header,
                          uint16_t sport,
                          uint16_t dport,
                          uint16_t txMsgId,
                          Ptr<Ipv4Interface> incomingInterface)
{
    NS_LOG_FUNCTION(this << completeMsg << header << sport << incomingInterface);

    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 dport,
                                                                 header.GetSource(),
                                                                 sport,
                                                                 incomingInterface);

    NS_ASSERT_MSG(!endPoints.empty(),
                  "XPassL4Protocol was able to find an endpoint when the CREDIT_REQUEST was "
                  "received, but now it couldn't");

    for (auto endPoint = endPoints.begin(); endPoint != endPoints.end(); endPoint++)
    {
        (*endPoint)->ForwardUp(completeMsg, header, sport, incomingInterface);
    }

    m_flowFinishTrace(completeMsg, header.GetSource(), header.GetDestination(), sport, dport,
                      (int)txMsgId);
}

void
XPassL4Protocol::ReceiveIcmp(Ipv4Address icmpSource,
                            uint8_t icmpTtl,
                            uint8_t icmpType,
                            uint8_t icmpCode,
                            uint32_t icmpInfo,
                            Ipv4Address payloadSource,
                            Ipv4Address payloadDestination,
                            const uint8_t payload[8])
{
    NS_LOG_FUNCTION(this << icmpSource << icmpTtl << icmpType << icmpCode << icmpInfo
                         << payloadSource << payloadDestination);
    uint16_t src;
    uint16_t dst;
    src = payload[0] << 8;
    src |= payload[1];
    dst = payload[2] << 8;
    dst |= payload[3];

    Ipv4EndPoint* endPoint = m_endPoints->SimpleLookup(payloadSource, src, payloadDestination, dst);
    if (endPoint)
    {
        endPoint->ForwardIcmp(icmpSource, icmpTtl, icmpType, icmpCode, icmpInfo);
    }
    else
    {
        NS_LOG_DEBUG("no endpoint found source=" << payloadSource
                                                 << ", destination=" << payloadDestination
                                                 << ", src=" << src << ", dst=" << dst);
    }
}

void
XPassL4Protocol::SetDownTarget(IpL4Protocol::DownTargetCallback callback)
{
    NS_LOG_FUNCTION(this);
    m_downTarget = callback;
}

void
XPassL4Protocol::SetDownTarget6(IpL4Protocol::DownTargetCallback6 callback)
{
    NS_LOG_FUNCTION(this);
    NS_FATAL_ERROR("XPassL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
}

IpL4Protocol::DownTargetCallback
XPassL4Protocol::GetDownTarget() const
{
    return m_downTarget;
}

IpL4Protocol::DownTargetCallback6
XPassL4Protocol::GetDownTarget6() const
{
    NS_FATAL_ERROR("XPassL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return m_downTarget6;
}

/******************************************************************************/

TypeId
XPassSendSession::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassSendSession").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

XPassSendSession::XPassSendSession(Ipv4Address saddr,
                                   Ipv4Address daddr,
                                   uint16_t sport,
                                   uint16_t dport,
                                   uint16_t txMsgId,
                                   uint32_t totalBytes,
                                   Ptr<XPassL4Protocol> xpass)
    : m_saddr(saddr),
      m_daddr(daddr),
      m_sport(sport),
      m_dport(dport),
      m_txMsgId(txMsgId),
      m_xpass(xpass),
      m_totalBytes(totalBytes),
      m_seqNo(0),
      m_state(CREDIT_REQUEST_SENT),
      m_creditsRecvdSinceStateEntry(0)
{
}

XPassSendSession::~XPassSendSession()
{
}

uint16_t
XPassSendSession::GetTxMsgId() const
{
    return m_txMsgId;
}

XPassSendSession::State
XPassSendSession::GetState() const
{
    return m_state;
}

Ipv4Address
XPassSendSession::GetPeerAddress() const
{
    return m_daddr;
}

uint16_t
XPassSendSession::GetPeerPort() const
{
    return m_dport;
}

void
XPassSendSession::SendCreditRequest()
{
    uint32_t remaining = m_totalBytes - m_seqNo;

    XPassHeader h;
    h.SetSrcPort(m_sport);
    h.SetDstPort(m_dport);
    h.SetTxMsgId(m_txMsgId);
    h.SetFlags(XPassHeader::CREDIT_REQUEST);
    h.SetSeqNo(m_seqNo);
    h.SetSendBufferRemaining(remaining);
    h.SetCreditSentTime(Simulator::Now().GetNanoSeconds());
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    m_xpass->SendDown(p, m_saddr, m_daddr);
}

void
XPassSendSession::SendDataPacket(uint32_t creditSeq, uint64_t creditSentTime)
{
    uint32_t remaining = m_totalBytes - m_seqNo;
    uint32_t maxSeg = m_xpass->GetMaxSegmentSize();
    uint32_t chunk = std::min(remaining, maxSeg);

    XPassHeader h;
    h.SetSrcPort(m_sport);
    h.SetDstPort(m_dport);
    h.SetTxMsgId(m_txMsgId);
    h.SetFlags(XPassHeader::DATA);
    h.SetSeqNo(m_seqNo);
    h.SetCreditSeq(creditSeq);
    h.SetCreditSentTime(creditSentTime);
    h.SetPayloadSize(chunk);

    Ptr<Packet> p = Create<Packet>(chunk);
    p->AddPacketTag(XPassDataStartTag(m_dataStartSeconds));
    p->AddHeader(h);
    m_xpass->SendDown(p, m_saddr, m_daddr);

    m_seqNo += chunk;
}

void
XPassSendSession::SendCreditStop()
{
    XPassHeader h;
    h.SetSrcPort(m_sport);
    h.SetDstPort(m_dport);
    h.SetTxMsgId(m_txMsgId);
    h.SetFlags(XPassHeader::CREDIT_STOP);
    h.SetSeqNo(m_seqNo);
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    m_xpass->SendDown(p, m_saddr, m_daddr);
}

void
XPassSendSession::Start()
{
    m_state = CREDIT_REQUEST_SENT;
    SendCreditRequest();
    m_rtxEvent =
        Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                            &XPassSendSession::ExpireRetransmitTimer,
                            this);
}

void
XPassSendSession::RecvCredit(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader)
{
    m_creditsRecvdSinceStateEntry++;

    if (m_state == CREDIT_REQUEST_SENT)
    {
        // The first credit confirms the receiver got our request: this is
        // the exact moment we're cleared to move data, the analogue of
        // TcpSocketBase's SYN_SENT->ESTABLISHED transition.
        Simulator::Cancel(m_rtxEvent);
        m_state = CREDIT_RECEIVING;
        m_dataStartSeconds = Simulator::Now().GetSeconds();
    }

    if (m_state == CREDIT_RECEIVING)
    {
        if (m_seqNo < m_totalBytes)
        {
            SendDataPacket(xpassHeader.GetCreditSeq(), xpassHeader.GetCreditSentTime());
            if (m_seqNo >= m_totalBytes)
            {
                m_state = CREDIT_STOP_SENT;
                m_creditsRecvdSinceStateEntry = 0;
                SendCreditStop();
                m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                                  &XPassSendSession::ExpireRetransmitTimer,
                                                  this);
            }
        }
    }
    // CREDIT_STOP_SENT/CLOSE_WAIT/CLOSED: a stray credit that raced with our
    // own CREDIT_STOP; remaining bytes are already 0, nothing to send.
}

void
XPassSendSession::RecvNack(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader)
{
    uint32_t ackNo = xpassHeader.GetAckNo();

    if (m_state == CREDIT_STOP_SENT || m_state == CLOSE_WAIT || m_state == CLOSED)
    {
        Simulator::Cancel(m_rtxEvent);
        m_seqNo = ackNo;
        m_state = CREDIT_REQUEST_SENT;
        m_creditsRecvdSinceStateEntry = 0;
        SendCreditRequest();
        m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                          &XPassSendSession::ExpireRetransmitTimer,
                                          this);
    }
    else // CREDIT_REQUEST_SENT or CREDIT_RECEIVING: rewind and resume, no new request needed.
    {
        m_seqNo = ackNo;
    }
}

void
XPassSendSession::ExpireRetransmitTimer()
{
    switch (m_state)
    {
    case CREDIT_REQUEST_SENT:
    case CREDIT_RECEIVING:
        // The confirmed reference only defines rtx behavior explicitly for
        // CREDIT_REQUEST_SENT/CREDIT_STOP_SENT/CLOSE_WAIT; an idle
        // CREDIT_RECEIVING session (no credits seen for a full timeout) is
        // treated the same way: re-send the request defensively.
        SendCreditRequest();
        m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                          &XPassSendSession::ExpireRetransmitTimer,
                                          this);
        break;

    case CREDIT_STOP_SENT:
        if (m_seqNo < m_totalBytes)
        {
            // A NACK-triggered rewind reintroduced remaining data since we
            // last sent CREDIT_STOP; go back to requesting credits.
            m_state = CREDIT_REQUEST_SENT;
            SendCreditRequest();
            m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                              &XPassSendSession::ExpireRetransmitTimer,
                                              this);
        }
        else
        {
            m_state = CLOSE_WAIT;
            m_creditsRecvdSinceStateEntry = 0;
            m_rtxEvent = Simulator::Schedule(m_xpass->GetCreditStopTimeout(),
                                              &XPassSendSession::ExpireRetransmitTimer,
                                              this);
        }
        break;

    case CLOSE_WAIT:
        if (m_creditsRecvdSinceStateEntry == 0)
        {
            // No credits arrived while waiting: the peer got our
            // CREDIT_STOP and stopped issuing. Done.
            m_state = CLOSED;
            m_xpass->ClearSendSession(m_txMsgId);
            return; // 'this' may now be destroyed; do not touch members.
        }
        else
        {
            m_creditsRecvdSinceStateEntry = 0;
            SendCreditStop();
            m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                              &XPassSendSession::ExpireRetransmitTimer,
                                              this);
        }
        break;

    case CLOSED:
        NS_FATAL_ERROR("XPassSendSession: retransmit timer fired while already closed.");
        break;
    }
}

/******************************************************************************/

TypeId
XPassRecvSession::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassRecvSession").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

XPassRecvSession::XPassRecvSession(Ipv4Address senderAddr,
                                   uint16_t senderPort,
                                   Ipv4Address receiverAddr,
                                   uint16_t receiverPort,
                                   uint16_t txMsgId,
                                   uint32_t totalBytes,
                                   const Ipv4Header& firstHeader,
                                   Ptr<Ipv4Interface> iface,
                                   Ptr<XPassL4Protocol> xpass)
    : m_senderAddr(senderAddr),
      m_senderPort(senderPort),
      m_receiverAddr(receiverAddr),
      m_receiverPort(receiverPort),
      m_txMsgId(txMsgId),
      m_firstIpv4Header(firstHeader),
      m_iface(iface),
      m_xpass(xpass),
      m_totalBytes(totalBytes),
      m_curCreditRate(0),
      m_w(0),
      m_canIncreaseW(true),
      m_creditTotal(0),
      m_creditDropped(0),
      m_lastCreditRateUpdate(Simulator::Now()),
      m_rtt(0),
      m_creditSeq(1),
      m_creditRecvNext(1),
      m_dataRecvNext(0),
      m_waitRetransmission(false),
      m_creditStopReceived(false)
{
}

XPassRecvSession::~XPassRecvSession()
{
}

uint16_t
XPassRecvSession::GetTxMsgId() const
{
    return m_txMsgId;
}

void
XPassRecvSession::Start()
{
    double alpha = m_xpass->GetInitialRateAlpha();
    uint32_t smallThresh = m_xpass->GetSmallFlowThresholdBytes();
    double lalpha = (m_totalBytes >= smallThresh)
                        ? alpha
                        : alpha * (double)m_totalBytes / (double)smallThresh;

    double maxRateBps = m_xpass->GetMaxCreditRate().GetBitRate() / 8.0;
    m_curCreditRate = lalpha * maxRateBps;

    // init(): reset w_ and the rate-update timestamp (confirmed body).
    m_w = m_xpass->GetWInit();
    m_canIncreaseW = true;
    m_lastCreditRateUpdate = Simulator::Now();

    EmitCredit();
}

void
XPassRecvSession::EmitCredit()
{
    if (m_creditStopReceived)
    {
        return; // Stop issuing credits once the sender has declared it's done.
    }

    uint32_t creditWireSize = m_xpass->GetCreditPacketSize();

    // Size the payload so the credit's total wire footprint (payload + XPass
    // header + IPv4 header + 2B point-to-point framing) matches the nominal
    // CreditPacketSize the pacing loop and the switch token buckets charge.
    XPassHeader sizer;
    Ipv4Header ipSizer;
    uint32_t overhead = sizer.GetSerializedSize() + ipSizer.GetSerializedSize() + 2;
    uint32_t creditPayload = (creditWireSize > overhead) ? (creditWireSize - overhead) : 0;

    XPassHeader h;
    h.SetSrcPort(m_receiverPort);
    h.SetDstPort(m_senderPort);
    h.SetTxMsgId(m_txMsgId);
    h.SetFlags(XPassHeader::CREDIT);
    h.SetAckNo(m_dataRecvNext);
    h.SetCreditSeq(m_creditSeq);
    h.SetCreditSentTime(Simulator::Now().GetNanoSeconds());
    h.SetPayloadSize(creditPayload);
    m_creditSeq++;

    Ptr<Packet> p = Create<Packet>(creditPayload);
    p->AddHeader(h);
    SocketIpTosTag tosTag;
    tosTag.SetTos(XPASS_CREDIT_TOS);
    p->ReplacePacketTag(tosTag);
    m_xpass->SendDown(p, m_receiverAddr, m_senderAddr);

    CreditFeedbackControl();

    double rateBps = std::max(m_curCreditRate, 1.0);
    double gapSeconds = creditWireSize / rateBps;
    double jitter = m_xpass->SampleJitter();
    gapSeconds = std::max(gapSeconds * (1.0 + jitter), 0.0);

    m_creditEvent =
        Simulator::Schedule(Seconds(gapSeconds), &XPassRecvSession::EmitCredit, this);
}

void
XPassRecvSession::CreditFeedbackControl()
{
    if (m_rtt <= 0)
    {
        return;
    }
    if ((Simulator::Now() - m_lastCreditRateUpdate) < Seconds(m_rtt))
    {
        return;
    }
    if (m_creditTotal == 0)
    {
        return;
    }

    double oldRate = m_curCreditRate;
    double lossRate = (double)m_creditDropped / (double)m_creditTotal;
    double maxRateBps = m_xpass->GetMaxCreditRate().GetBitRate() / 8.0;
    double targetLoss = (1.0 - m_curCreditRate / maxRateBps) * m_xpass->GetTargetLossScaling();
    double avgCreditSize = m_xpass->GetCreditPacketSize();
    double minRate = avgCreditSize / m_rtt;
    double elapsed = (Simulator::Now() - m_lastCreditRateUpdate).GetSeconds();

    if (lossRate > targetLoss)
    {
        if (lossRate >= 1.0)
        {
            m_curCreditRate = avgCreditSize / m_rtt;
        }
        else
        {
            m_curCreditRate = avgCreditSize * (m_creditTotal - m_creditDropped) / elapsed *
                               (1.0 + targetLoss);
        }
        if (m_curCreditRate > oldRate)
        {
            m_curCreditRate = oldRate;
        }
        m_w = std::max(m_w / 2.0, m_xpass->GetMinW());
        m_canIncreaseW = false;
    }
    else
    {
        if (m_canIncreaseW)
        {
            // Paper Algorithm 1, line 8 / Sec 3.2: "When no congestion is
            // detected for two update periods, we increase w by averaging
            // its current value and the maximum value, 0.5" -- an
            // exponential catch-up toward wmax, not a fixed linear step.
            m_w = (m_w + 0.5) / 2.0;
        }
        else
        {
            m_canIncreaseW = true;
        }
        if (m_curCreditRate < maxRateBps)
        {
            // Algorithm 1, line 9: cur_rate = (1-w)*cur_rate + w*max_rate*(1+target_loss)
            m_curCreditRate =
                (1.0 - m_w) * m_curCreditRate + m_w * maxRateBps * (1.0 + targetLoss);
        }
    }

    if (m_curCreditRate > maxRateBps)
    {
        m_curCreditRate = maxRateBps;
    }
    if (m_curCreditRate < minRate)
    {
        m_curCreditRate = minRate;
    }

    m_creditTotal = 0;
    m_creditDropped = 0;
    m_lastCreditRateUpdate = Simulator::Now();

    m_xpass->FireCreditRateTrace(m_txMsgId, m_curCreditRate);
}

void
XPassRecvSession::SendNack()
{
    XPassHeader h;
    h.SetSrcPort(m_receiverPort);
    h.SetDstPort(m_senderPort);
    h.SetTxMsgId(m_txMsgId);
    h.SetFlags(XPassHeader::NACK);
    h.SetAckNo(m_dataRecvNext);
    h.SetPayloadSize(0);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(h);
    m_xpass->SendDown(p, m_receiverAddr, m_senderAddr);

    m_rtxEvent = Simulator::Schedule(m_xpass->GetRetransmitTimeout(),
                                      &XPassRecvSession::ExpireRetransmitTimer,
                                      this);
}

void
XPassRecvSession::ExpireRetransmitTimer()
{
    if (m_waitRetransmission)
    {
        SendNack();
    }
}

void
XPassRecvSession::RecvData(Ptr<Packet> packet,
                          const Ipv4Header& ipv4Header,
                          const XPassHeader& xpassHeader)
{
    // --- Congestion signal: gaps in the echoed credit_seq (confirmed) ---
    uint32_t creditSeq = xpassHeader.GetCreditSeq();
    int64_t distance = (int64_t)creditSeq - (int64_t)m_creditRecvNext;
    if (distance >= 0)
    {
        m_creditTotal += (uint32_t)(distance + 1);
        m_creditDropped += (uint32_t)distance;
        m_creditRecvNext = creditSeq + 1;
    }
    // A negative distance is a harmless duplicate/reordered echo of a
    // credit_seq already accounted for; ignore it.

    // --- RTT sample from the echoed credit timestamp ---
    // update_rtt()'s exact body could not be retrieved from the reference
    // source (flagged during the ns2-xpass research pass); this is a
    // standard EWMA smoother over the one-way echoed sample, a reasonable
    // stand-in given the confirmed use of m_rtt elsewhere in the formula.
    int64_t sentNs = (int64_t)xpassHeader.GetCreditSentTime();
    double sampleRtt = (Simulator::Now() - Time::FromInteger(sentNs, Time::NS)).GetSeconds();
    if (sampleRtt > 0)
    {
        m_rtt = (m_rtt <= 0) ? sampleRtt : (0.875 * m_rtt + 0.125 * sampleRtt);
    }

    // Latch the sender's data-start timestamp (echoed on every DATA packet)
    // the first time we see it, so it survives to TryForwardUp() regardless
    // of packet reordering.
    if (m_dataStartSeconds < 0)
    {
        XPassDataStartTag startTag;
        if (packet->PeekPacketTag(startTag))
        {
            m_dataStartSeconds = startTag.GetDataStartSeconds();
        }
    }

    // --- Data reassembly + NACK-on-gap ---
    uint32_t seqNo = xpassHeader.GetSeqNo();
    uint32_t payloadSize = xpassHeader.GetPayloadSize();

    if (seqNo < m_dataRecvNext)
    {
        return; // Duplicate, already have it.
    }

    if (seqNo == m_dataRecvNext)
    {
        m_dataRecvNext += payloadSize;
        m_waitRetransmission = false;
        Simulator::Cancel(m_rtxEvent);

        auto it = m_recvBuffer.find(m_dataRecvNext);
        while (it != m_recvBuffer.end())
        {
            uint32_t bufferedSize = it->second->GetSize();
            m_recvBuffer.erase(it);
            m_dataRecvNext += bufferedSize;
            it = m_recvBuffer.find(m_dataRecvNext);
        }
    }
    else // seqNo > m_dataRecvNext: a gap.
    {
        m_recvBuffer[seqNo] = packet;
        if (!m_waitRetransmission)
        {
            m_waitRetransmission = true;
            SendNack();
        }
    }

    TryForwardUp();
}

void
XPassRecvSession::RecvCreditStop(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader)
{
    m_creditStopReceived = true;
    Simulator::Cancel(m_creditEvent);

    // The sender believes it delivered everything. If bytes are still
    // missing, the tail of the flow was dropped and no later DATA will ever
    // expose the gap: NACK now so the sender rewinds, re-requests credits
    // (which RestartCredits() will answer), and retransmits.
    if (m_dataRecvNext < m_totalBytes && !m_waitRetransmission)
    {
        m_waitRetransmission = true;
        SendNack();
    }

    TryForwardUp();
}

void
XPassRecvSession::RestartCredits()
{
    if (!m_creditStopReceived || m_dataRecvNext >= m_totalBytes)
    {
        return; // Loop still running, or nothing left to ask for.
    }
    m_creditStopReceived = false;
    Simulator::Cancel(m_creditEvent);
    EmitCredit();
}

void
XPassRecvSession::TryForwardUp()
{
    if (!m_creditStopReceived || m_dataRecvNext < m_totalBytes)
    {
        return;
    }

    Simulator::Cancel(m_creditEvent);
    Simulator::Cancel(m_rtxEvent);

    Ptr<Packet> completeMsg = Create<Packet>(m_totalBytes);
    if (m_dataStartSeconds >= 0)
    {
        completeMsg->AddPacketTag(XPassDataStartTag(m_dataStartSeconds));
    }
    m_xpass->ForwardUp(completeMsg,
                      m_firstIpv4Header,
                      m_senderPort,
                      m_receiverPort,
                      m_txMsgId,
                      m_iface);
    // 'this' may now be destroyed.
    m_xpass->ClearRecvSession(
        XPassL4Protocol::MakeRecvSessionKey(m_senderAddr, m_senderPort, m_txMsgId));
}

} // namespace ns3
