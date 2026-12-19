/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-l4-protocol.h"

#include "homa-socket-factory.h"
#include "homa-socket.h"
#include "ipv4-end-point-demux.h"
#include "ipv4-end-point.h"
#include "ipv4-l3-protocol.h"

#include "ns3/abort.h"
#include "ns3/assert.h"
#include "ns3/boolean.h"
#include "ns3/ipv4-route.h"
#include "ns3/log.h"
#include "ns3/net-device.h"
#include "ns3/node.h"
#include "ns3/object-vector.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/string.h"
#include "ns3/uinteger.h"

#include <algorithm>
#include <limits>
#include <numeric>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("HomaL4Protocol");

NS_OBJECT_ENSURE_REGISTERED(HomaL4Protocol);

/* The protocol is not standardized yet. Using a temporary number. */
const uint8_t HomaL4Protocol::PROT_NUMBER = 198;

TypeId
HomaL4Protocol::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaL4Protocol")
            .SetParent<IpL4Protocol>()
            .SetGroupName("Internet")
            .AddConstructor<HomaL4Protocol>()
            .AddAttribute("SocketList",
                          "The list of sockets associated to this protocol.",
                          ObjectVectorValue(),
                          MakeObjectVectorAccessor(&HomaL4Protocol::m_sockets),
                          MakeObjectVectorChecker<HomaSocket>())
            .AddAttribute("RttPackets",
                          "The number of packets required for full utilization, ie. BDP.",
                          UintegerValue(10),
                          MakeUintegerAccessor(&HomaL4Protocol::m_bdp),
                          MakeUintegerChecker<uint16_t>())
            .AddAttribute("NumTotalPrioBands",
                          "Total number of priority levels used within the network",
                          UintegerValue(8),
                          MakeUintegerAccessor(&HomaL4Protocol::m_numTotalPrioBands),
                          MakeUintegerChecker<uint8_t>())
            .AddAttribute("NumUnschedPrioBands",
                          "Number of priority bands dedicated for unscheduled packets",
                          UintegerValue(2),
                          MakeUintegerAccessor(&HomaL4Protocol::m_numUnschedPrioBands),
                          MakeUintegerChecker<uint8_t>())
            .AddAttribute("OvercommitLevel",
                          "Minimum number of messages to Grant at the same time",
                          UintegerValue(6),
                          MakeUintegerAccessor(&HomaL4Protocol::m_overcommitLevel),
                          MakeUintegerChecker<uint8_t>())
            .AddAttribute(
                "InbndRtxTimeout",
                "Time value to determine the retransmission timeout of InboundMsgs",
                TimeValue(MilliSeconds(1)),
                MakeTimeAccessor(&HomaL4Protocol::m_inboundRtxTimeout),
                MakeTimeChecker(MicroSeconds(0)))
            .AddAttribute(
                "OutbndRtxTimeout",
                "Time value to determine the timeout of OutboundMsgs",
                TimeValue(MilliSeconds(10)),
                MakeTimeAccessor(&HomaL4Protocol::m_outboundRtxTimeout),
                MakeTimeChecker(MicroSeconds(0)))
            .AddAttribute("MaxRtxCnt",
                          "Maximum allowed consecutive rtx timeout count per message",
                          UintegerValue(5),
                          MakeUintegerAccessor(&HomaL4Protocol::m_maxNumRtxPerMsg),
                          MakeUintegerChecker<uint16_t>())
            .AddAttribute(
                "OptimizeMemory",
                "High performant mode (only packet sizes are stored to save from memory).",
                BooleanValue(true),
                MakeBooleanAccessor(&HomaL4Protocol::m_memIsOptimized),
                MakeBooleanChecker())
            .AddTraceSource("MsgBegin",
                            "Trace source indicating a message has been delivered to "
                            "the HomaL4Protocol by the sender application layer.",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_msgBeginTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("MsgFinish",
                            "Trace source indicating a message has been delivered to "
                            "the receiver application by the HomaL4Protocol layer.",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_msgFinishTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("MsgAcked",
                            "Trace source indicating the final ACK of an outbound "
                            "message has arrived back at the sender (full round-trip "
                            "completion, the moment TCP baselines stamp their FCT).",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_msgAckedTrace),
                            "ns3::HomaL4Protocol::MsgAckedTracedCallback")
            .AddTraceSource("DataPktArrival",
                            "Trace source indicating a DATA packet has arrived "
                            "to the HomaL4Protocol layer.",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_dataRecvTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("DataPktDeparture",
                            "Trace source indicating a DATA packet has departed "
                            "from the HomaL4Protocol layer.",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_dataSendTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("CtrlPktArrival",
                            "Trace source indicating a control packet has arrived "
                            "to the HomaL4Protocol layer.",
                            MakeTraceSourceAccessor(&HomaL4Protocol::m_ctrlRecvTrace),
                            "ns3::Packet::TracedCallback");
    return tid;
}

HomaL4Protocol::HomaL4Protocol()
    : m_endPoints(new Ipv4EndPointDemux()),
      m_mtu(0),
      m_nextTimeTxQueWillBeEmpty(Time(0))
{
    NS_LOG_FUNCTION(this);

    m_sendScheduler = CreateObject<HomaSendScheduler>(this);
    m_recvScheduler = CreateObject<HomaRecvScheduler>(this);
}

HomaL4Protocol::~HomaL4Protocol()
{
    NS_LOG_FUNCTION(this);
}

void
HomaL4Protocol::SetNode(Ptr<Node> node)
{
    NS_LOG_FUNCTION(this << node);

    m_node = node;

    /*
     * Discover the MTU and the link rate of the (single) interface of the
     * host. The device type is not assumed; any NetDevice exposing a
     * "DataRate" attribute (e.g. PointToPointNetDevice) works.
     */
    NS_ABORT_MSG_UNLESS(m_node->GetNDevices() > 0,
                        "HomaL4Protocol requires the node to have at least one NetDevice.");

    for (uint32_t i = 0; i < m_node->GetNDevices(); i++)
    {
        Ptr<NetDevice> device = m_node->GetDevice(i);
        DataRateValue dataRate;
        if (device->GetAttributeFailSafe("DataRate", dataRate))
        {
            m_mtu = device->GetMtu();
            m_linkRate = dataRate.Get();
            break;
        }
    }
    NS_ABORT_MSG_UNLESS(m_mtu > 0,
                        "HomaL4Protocol could not find a NetDevice with a DataRate attribute "
                        "on node "
                            << m_node->GetId());

    m_nextTimeTxQueWillBeEmpty = Simulator::Now();
}

Ptr<Node>
HomaL4Protocol::GetNode() const
{
    return m_node;
}

uint32_t
HomaL4Protocol::GetMtu() const
{
    return m_mtu;
}

uint16_t
HomaL4Protocol::GetBdp() const
{
    return m_bdp;
}

double
HomaL4Protocol::GetLinkRateMbps() const
{
    double bps = m_linkRate.GetBitRate();
    return (bps > 0.0) ? bps / 1e6 : 50000.0;
}

int
HomaL4Protocol::GetProtocolNumber() const
{
    return PROT_NUMBER;
}

Time
HomaL4Protocol::GetInboundRtxTimeout() const
{
    return m_inboundRtxTimeout;
}

Time
HomaL4Protocol::GetOutboundRtxTimeout() const
{
    return m_outboundRtxTimeout;
}

uint16_t
HomaL4Protocol::GetMaxNumRtxPerMsg() const
{
    return m_maxNumRtxPerMsg;
}

uint8_t
HomaL4Protocol::GetNumTotalPrioBands() const
{
    return m_numTotalPrioBands;
}

uint8_t
HomaL4Protocol::GetNumUnschedPrioBands() const
{
    return m_numUnschedPrioBands;
}

uint8_t
HomaL4Protocol::GetOvercommitLevel() const
{
    return m_overcommitLevel;
}

bool
HomaL4Protocol::MemIsOptimized() const
{
    return m_memIsOptimized;
}

void
HomaL4Protocol::NotifyNewAggregate()
{
    NS_LOG_FUNCTION(this);
    Ptr<Node> node = this->GetObject<Node>();
    Ptr<Ipv4> ipv4 = this->GetObject<Ipv4>();

    NS_ASSERT_MSG(ipv4, "Homa L4 Protocol supports only IPv4.");

    if (!m_node)
    {
        if (node && ipv4)
        {
            this->SetNode(node);
            Ptr<HomaSocketFactory> homaFactory = CreateObject<HomaSocketFactory>();
            homaFactory->SetHoma(this);
            node->AggregateObject(homaFactory);

            NS_ASSERT(m_mtu); // m_mtu is set inside SetNode() above.
            NS_ASSERT_MSG(m_numTotalPrioBands > m_numUnschedPrioBands,
                          "Total number of priority bands should be larger than the number of "
                          "bands dedicated for unscheduled packets.");
            NS_ASSERT(m_outboundRtxTimeout != Time(0));
            NS_ASSERT(m_inboundRtxTimeout != Time(0));
        }
    }

    if (ipv4 && m_downTarget.IsNull())
    {
        // Register this instance as one of the upper targets of the IP layer
        ipv4->Insert(this);
        // Set our down target to the IPv4 send function
        this->SetDownTarget(MakeCallback(&Ipv4::Send, ipv4));
    }
    IpL4Protocol::NotifyNewAggregate();
}

void
HomaL4Protocol::DoDispose()
{
    NS_LOG_FUNCTION(this);
    for (auto& socket : m_sockets)
    {
        socket = nullptr;
    }
    m_sockets.clear();

    if (m_endPoints)
    {
        delete m_endPoints;
        m_endPoints = nullptr;
    }

    m_node = nullptr;
    m_downTarget.Nullify();
    IpL4Protocol::DoDispose();
}

/*
 * This method is called by the HomaSocketFactory associated with m_node,
 * which returns a socket that is tied to this HomaL4Protocol instance.
 */
Ptr<Socket>
HomaL4Protocol::CreateSocket()
{
    NS_LOG_FUNCTION(this);
    Ptr<HomaSocket> socket = CreateObject<HomaSocket>();
    socket->SetNode(m_node);
    socket->SetHoma(this);
    m_sockets.push_back(socket);
    return socket;
}

Ipv4EndPoint*
HomaL4Protocol::Allocate()
{
    NS_LOG_FUNCTION(this);
    return m_endPoints->Allocate();
}

Ipv4EndPoint*
HomaL4Protocol::Allocate(Ipv4Address address)
{
    NS_LOG_FUNCTION(this << address);
    return m_endPoints->Allocate(address);
}

Ipv4EndPoint*
HomaL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, uint16_t port)
{
    NS_LOG_FUNCTION(this << boundNetDevice << port);
    return m_endPoints->Allocate(boundNetDevice, port);
}

Ipv4EndPoint*
HomaL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice, Ipv4Address address, uint16_t port)
{
    NS_LOG_FUNCTION(this << boundNetDevice << address << port);
    return m_endPoints->Allocate(boundNetDevice, address, port);
}

Ipv4EndPoint*
HomaL4Protocol::Allocate(Ptr<NetDevice> boundNetDevice,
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
HomaL4Protocol::DeAllocate(Ipv4EndPoint* endPoint)
{
    NS_LOG_FUNCTION(this << endPoint);
    m_endPoints->DeAllocate(endPoint);
}

void
HomaL4Protocol::NotifyMsgAcked(uint64_t msgSizeBytes,
                               Ipv4Address saddr,
                               Ipv4Address daddr,
                               uint16_t sport,
                               uint16_t dport,
                               double minBw)
{
    NS_LOG_FUNCTION(this << msgSizeBytes << saddr << daddr << sport << dport << minBw);
    m_msgAckedTrace(msgSizeBytes, saddr, daddr, sport, dport, minBw);
}

void
HomaL4Protocol::KickSendScheduler()
{
    m_sendScheduler->KickTx();
}

void
HomaL4Protocol::Send(Ptr<Packet> message,
                     Ipv4Address saddr,
                     Ipv4Address daddr,
                     uint16_t sport,
                     uint16_t dport)
{
    NS_LOG_FUNCTION(this << message << saddr << daddr << sport << dport);

    Send(message, saddr, daddr, sport, dport, nullptr);
}

void
HomaL4Protocol::Send(Ptr<Packet> message,
                     Ipv4Address saddr,
                     Ipv4Address daddr,
                     uint16_t sport,
                     uint16_t dport,
                     Ptr<Ipv4Route> route)
{
    NS_LOG_FUNCTION(this << message << saddr << daddr << sport << dport << route);

    Ptr<HomaOutboundMsg> outMsg =
        CreateObject<HomaOutboundMsg>(message, saddr, daddr, sport, dport, this);
    outMsg->SetRoute(route);

    int txMsgId = m_sendScheduler->ScheduleNewMsg(outMsg);

    if (txMsgId >= 0)
    {
        m_msgBeginTrace(message, saddr, daddr, sport, dport, txMsgId);
    }
}

/*
 * This method is called either by the associated HomaSendScheduler after the
 * next data packet to transmit is selected, or by the associated
 * HomaRecvScheduler once a control packet is generated. The selected packet
 * is then pushed down to the lower IP layer.
 */
void
HomaL4Protocol::SendDown(Ptr<Packet> packet,
                         Ipv4Address saddr,
                         Ipv4Address daddr,
                         Ptr<Ipv4Route> route)
{
    NS_LOG_FUNCTION(this << packet << saddr << daddr << route);

    HomaHeader homaHeader;
    packet->PeekHeader(homaHeader);

    Ipv4Header iph;
    // 2 bytes of PPP framing overhead (the internet module cannot depend on
    // the point-to-point module for PppHeader)
    constexpr uint32_t l2FramingOverhead = 2;
    uint32_t headerSize = iph.GetSerializedSize() + l2FramingOverhead;
    Time timeToSerialize = m_linkRate.CalculateBytesTxTime(packet->GetSize() + headerSize);

    if (Simulator::Now() <= m_nextTimeTxQueWillBeEmpty)
    {
        m_nextTimeTxQueWillBeEmpty += timeToSerialize;
    }
    else
    {
        m_nextTimeTxQueWillBeEmpty = Simulator::Now() + timeToSerialize;
    }

    if (homaHeader.GetFlags() & HomaHeader::Flags_t::DATA)
    {
        uint32_t payloadSize = std::min(m_mtu - iph.GetSerializedSize() - homaHeader.GetSerializedSize(),
                                        MAX_PAYLOAD_BYTES);
        uint32_t msgSizeBytes = homaHeader.GetMsgSize();
        auto msgSizePkts = (uint16_t)(msgSizeBytes / payloadSize + (msgSizeBytes % payloadSize != 0));
        uint32_t grantEnd = static_cast<uint32_t>(homaHeader.GetGrantOffset()) + 1;
        uint32_t deliveredPkts = (grantEnd > m_bdp) ? grantEnd - m_bdp : 0;
        uint16_t remainingPkts =
            (deliveredPkts >= msgSizePkts) ? 0 : msgSizePkts - deliveredPkts;
        m_dataSendTrace(packet,
                        saddr,
                        daddr,
                        homaHeader.GetSrcPort(),
                        homaHeader.GetDstPort(),
                        homaHeader.GetTxMsgId(),
                        homaHeader.GetPktOffset(),
                        remainingPkts);
    }

    m_downTarget(packet, saddr, daddr, PROT_NUMBER, route);
}

Time
HomaL4Protocol::GetTimeToDrainTxQueue()
{
    NS_LOG_FUNCTION(this);

    if (Simulator::Now() < m_nextTimeTxQueWillBeEmpty)
    {
        return m_nextTimeTxQueWillBeEmpty - Simulator::Now();
    }
    return Time(0);
}

/*
 * This method is called by the lower IP layer upon arrival of a new packet
 * from the network. The method classifies the packet and forwards it to the
 * appropriate scheduler (send or receive).
 */
IpL4Protocol::RxStatus
HomaL4Protocol::Receive(Ptr<Packet> packet, const Ipv4Header& header, Ptr<Ipv4Interface> interface)
{
    NS_LOG_FUNCTION(this << packet << header << interface);

    NS_ASSERT(header.GetProtocol() == PROT_NUMBER);

    Ptr<Packet> cp = packet->Copy();

    HomaHeader homaHeader;
    cp->RemoveHeader(homaHeader);
    NS_ASSERT_MSG(cp->GetSize() == homaHeader.GetPayloadSize(),
                  "HomaL4Protocol (" << this
                                     << ") received a packet whose payload size doesn't match "
                                        "the Homa header field!");

    NS_LOG_DEBUG("Looking up dst " << header.GetDestination() << " port "
                                   << homaHeader.GetDstPort());
    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 homaHeader.GetDstPort(),
                                                                 header.GetSource(),
                                                                 homaHeader.GetSrcPort(),
                                                                 interface);
    if (endPoints.empty())
    {
        NS_LOG_LOGIC("RX_ENDPOINT_UNREACH");
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    // The Homa protocol logic starts here
    uint8_t rxFlag = homaHeader.GetFlags();
    if ((rxFlag & HomaHeader::Flags_t::DATA) || (rxFlag & HomaHeader::Flags_t::BUSY))
    {
        m_recvScheduler->ReceivePacket(cp, header, homaHeader, interface);
    }
    else if ((rxFlag & HomaHeader::Flags_t::GRANT) || (rxFlag & HomaHeader::Flags_t::RESEND) ||
             (rxFlag & HomaHeader::Flags_t::ACK))
    {
        m_sendScheduler->CtrlPktRecvdForOutboundMsg(header, homaHeader);
    }
    else
    {
        NS_LOG_ERROR("ERROR: HomaL4Protocol received an unknown type of a packet: "
                     << HomaHeader::FlagsToString(rxFlag));
        return IpL4Protocol::RX_ENDPOINT_UNREACH;
    }

    if (rxFlag & HomaHeader::Flags_t::DATA)
    {
        m_dataRecvTrace(cp,
                        header.GetSource(),
                        header.GetDestination(),
                        homaHeader.GetSrcPort(),
                        homaHeader.GetDstPort(),
                        homaHeader.GetTxMsgId(),
                        homaHeader.GetPktOffset(),
                        homaHeader.GetPrio());
    }
    else
    {
        m_ctrlRecvTrace(cp,
                        header.GetSource(),
                        header.GetDestination(),
                        homaHeader.GetSrcPort(),
                        homaHeader.GetDstPort(),
                        homaHeader.GetFlags(),
                        homaHeader.GetGrantOffset(),
                        homaHeader.GetPrio());
    }

    return IpL4Protocol::RX_OK;
}

IpL4Protocol::RxStatus
HomaL4Protocol::Receive(Ptr<Packet> packet, const Ipv6Header& header, Ptr<Ipv6Interface> interface)
{
    NS_FATAL_ERROR_CONT("HomaL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return IpL4Protocol::RX_ENDPOINT_UNREACH;
}

/*
 * This method is called by the HomaRecvScheduler every time a message is
 * ready to be forwarded up to the applications.
 */
void
HomaL4Protocol::ForwardUp(Ptr<Packet> completeMsg,
                          const Ipv4Header& header,
                          uint16_t sport,
                          uint16_t dport,
                          uint16_t txMsgId,
                          Ptr<Ipv4Interface> incomingInterface)
{
    NS_LOG_FUNCTION(this << completeMsg << header << sport << incomingInterface);

    NS_LOG_DEBUG("Looking up dst " << header.GetDestination() << " port " << dport);
    Ipv4EndPointDemux::EndPoints endPoints = m_endPoints->Lookup(header.GetDestination(),
                                                                 dport,
                                                                 header.GetSource(),
                                                                 sport,
                                                                 incomingInterface);

    NS_ASSERT_MSG(!endPoints.empty(),
                  "HomaL4Protocol was able to find an endpoint when the msg was received, "
                  "but now it couldn't");

    for (auto endPoint = endPoints.begin(); endPoint != endPoints.end(); endPoint++)
    {
        (*endPoint)->ForwardUp(completeMsg, header, sport, incomingInterface);
    }

    m_msgFinishTrace(completeMsg,
                     header.GetSource(),
                     header.GetDestination(),
                     sport,
                     dport,
                     (int)txMsgId);
}

// Inherited from IpL4Protocol (not used for Homa transport purposes)
void
HomaL4Protocol::ReceiveIcmp(Ipv4Address icmpSource,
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
HomaL4Protocol::SetDownTarget(IpL4Protocol::DownTargetCallback callback)
{
    NS_LOG_FUNCTION(this);
    m_downTarget = callback;
}

void
HomaL4Protocol::SetDownTarget6(IpL4Protocol::DownTargetCallback6 callback)
{
    NS_LOG_FUNCTION(this);
    NS_FATAL_ERROR("HomaL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
}

IpL4Protocol::DownTargetCallback
HomaL4Protocol::GetDownTarget() const
{
    return m_downTarget;
}

IpL4Protocol::DownTargetCallback6
HomaL4Protocol::GetDownTarget6() const
{
    NS_FATAL_ERROR("HomaL4Protocol currently doesn't support IPv6. Use IPv4 instead.");
    return m_downTarget6;
}

/******************************************************************************/

TypeId
HomaOutboundMsg::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaOutboundMsg").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

HomaOutboundMsg::HomaOutboundMsg(Ptr<Packet> message,
                                 Ipv4Address saddr,
                                 Ipv4Address daddr,
                                 uint16_t sport,
                                 uint16_t dport,
                                 Ptr<HomaL4Protocol> homa)
    : m_saddr(saddr),
      m_daddr(daddr),
      m_sport(sport),
      m_dport(dport),
      m_route(nullptr),
      m_homa(homa),
      m_prio(0),
      m_prioSetByReceiver(false),
      m_numRtxWithoutProgress(0),
      m_isExpired(false),
      m_startTime(Simulator::Now()),
      m_winAckBytes(0),
      m_prevTimeUs(0.0),
      m_bw(1.0),
      m_minBw(1.0)
{
    NS_LOG_FUNCTION(this);

    m_msgSizeBytes = message->GetSize();
    // The remaining undelivered size equals the total size in the beginning
    m_remainingBytes = m_msgSizeBytes;

    HomaHeader homah;
    Ipv4Header ipv4h;
    m_maxPayloadSize = std::min(m_homa->GetMtu() - homah.GetSerializedSize() - ipv4h.GetSerializedSize(),
                                HomaL4Protocol::MAX_PAYLOAD_BYTES);

    // Packetize the message into MTU-sized packets and store the state
    uint64_t unpacketizedBytes = m_msgSizeBytes;
    uint16_t numPkts = 0;
    while (unpacketizedBytes > 0)
    {
        uint32_t nextPktSize = static_cast<uint32_t>(
            std::min(unpacketizedBytes, static_cast<uint64_t>(m_maxPayloadSize)));

        if (m_homa->MemIsOptimized())
        {
            m_pktSizes.push_back(nextPktSize);
        }
        else
        {
            m_packets.push_back(
                message->CreateFragment(m_msgSizeBytes - unpacketizedBytes, nextPktSize));
        }

        m_pktTxQ.push(numPkts);

        unpacketizedBytes -= nextPktSize;
        numPkts++;
    }
    NS_ASSERT(numPkts ==
              m_msgSizeBytes / m_maxPayloadSize + (m_msgSizeBytes % m_maxPayloadSize != 0));

    // The first BDP worth of packets are unscheduled (sent without a grant)
    m_maxGrantedIdx = std::min((uint16_t)(m_homa->GetBdp() - 1), numPkts);

}

HomaOutboundMsg::~HomaOutboundMsg()
{
    NS_LOG_FUNCTION(this);
}

void
HomaOutboundMsg::SetRoute(Ptr<Ipv4Route> route)
{
    m_route = route;
}

Ptr<Ipv4Route>
HomaOutboundMsg::GetRoute() const
{
    return m_route;
}

uint64_t
HomaOutboundMsg::GetRemainingBytes() const
{
    return m_remainingBytes;
}

uint64_t
HomaOutboundMsg::GetMsgSizeBytes() const
{
    return m_msgSizeBytes;
}

uint16_t
HomaOutboundMsg::GetMsgSizePkts() const
{
    return m_msgSizeBytes / m_maxPayloadSize + (m_msgSizeBytes % m_maxPayloadSize != 0);
}

Ipv4Address
HomaOutboundMsg::GetSrcAddress() const
{
    return m_saddr;
}

Ipv4Address
HomaOutboundMsg::GetDstAddress() const
{
    return m_daddr;
}

uint16_t
HomaOutboundMsg::GetSrcPort() const
{
    return m_sport;
}

uint16_t
HomaOutboundMsg::GetDstPort() const
{
    return m_dport;
}

uint16_t
HomaOutboundMsg::GetMaxGrantedIdx() const
{
    return m_maxGrantedIdx;
}

bool
HomaOutboundMsg::IsExpired() const
{
    return m_isExpired;
}

uint8_t
HomaOutboundMsg::GetPrio(uint16_t pktOffset) const
{
    if (!m_prioSetByReceiver)
    {
        /*
         * Unscheduled packets: small messages get the highest priority.
         * The threshold value is a heuristic; ideally it would be derived
         * from the distribution of message sizes in the workload.
         */
        if (this->GetMsgSizePkts() < 13)
        {
            return 0;
        }
        return m_homa->GetNumUnschedPrioBands() - 1;
    }
    return m_prio;
}

EventId
HomaOutboundMsg::GetRtxEvent() const
{
    return m_rtxEvent;
}

void
HomaOutboundMsg::SetRtxEvent(EventId rtxEvent)
{
    m_rtxEvent = rtxEvent;
}

bool
HomaOutboundMsg::GetNextPktOffset(uint16_t& pktOffset) const
{
    NS_LOG_FUNCTION(this);

    if (!m_pktTxQ.empty())
    {
        uint16_t nextPktOffset = m_pktTxQ.top();

        if (nextPktOffset <= m_maxGrantedIdx && nextPktOffset < this->GetMsgSizePkts())
        {
            // The selected packet is not delivered and not in flight
            NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") can send packet " << nextPktOffset
                                             << " next.");
            pktOffset = nextPktOffset;
            return true;
        }
    }
    NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") doesn't have any packet to send!");
    return false;
}

Ptr<Packet>
HomaOutboundMsg::RemoveNextPktFromTxQ(uint16_t pktOffset)
{
    NS_LOG_FUNCTION(this << pktOffset);

    NS_ASSERT_MSG(!m_pktTxQ.empty(), "HomaOutboundMsg can't send a pkt if its TX queue is empty!");
    NS_ASSERT_MSG(m_pktTxQ.top() == pktOffset,
                  "HomaOutboundMsg can only send the packet at the head of the TX queue!");

    /*
     * In case a pktOffset was added multiple times to the TX queue,
     * remove all instances at once to prevent redundant transmissions.
     */
    while (!m_pktTxQ.empty() && m_pktTxQ.top() == pktOffset)
    {
        m_pktTxQ.pop();
    }

    if (m_homa->MemIsOptimized())
    {
        return Create<Packet>(m_pktSizes[pktOffset]);
    }
    return m_packets[pktOffset]->Copy();
}

/*
 * This method updates the state of the outbound message upon receipt of a
 * GRANT. The state is updated only if the granted packet index is larger
 * than the highest grant index received so far, so that reordered Grants
 * are ignored.
 */
void
HomaOutboundMsg::HandleGrantOffset(const HomaHeader& homaHeader)
{
    NS_LOG_FUNCTION(this << homaHeader);

    uint16_t grantOffset = homaHeader.GetGrantOffset();
    // RESENDs for unscheduled messages (fully granted at admission) echo the
    // receiver's grant index, which uses msgSizePkts as the "fully granted"
    // sentinel; clamp instead of asserting.
    grantOffset = std::min(grantOffset, this->GetMsgSizePkts());

    if (grantOffset > m_maxGrantedIdx)
    {
        NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") is increasing the Grant index to "
                                         << grantOffset << ".");

        m_maxGrantedIdx = grantOffset;

        uint8_t prio = homaHeader.GetPrio();
        NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") is setting priority to " << (uint16_t)prio
                                         << ".");
        m_prio = prio;
        m_prioSetByReceiver = true;
        UpdateRemainingFromGrant();
    }
    else
    {
        NS_LOG_LOGIC("HomaOutboundMsg ("
                     << this << ") has received an out-of-order Grant. State is not updated!");
    }
}

void
HomaOutboundMsg::HandleResend(const HomaHeader& homaHeader)
{
    NS_LOG_FUNCTION(this << homaHeader);

    NS_ASSERT(homaHeader.GetFlags() & HomaHeader::Flags_t::RESEND);

    m_pktTxQ.push(homaHeader.GetPktOffset());

    uint16_t grantOffset = homaHeader.GetGrantOffset();
    // Same sentinel clamp as in HandleGrantOffset (see comment there)
    grantOffset = std::min(grantOffset, this->GetMsgSizePkts());

    if (grantOffset > m_maxGrantedIdx)
    {
        NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") is increasing the Grant index to "
                                         << grantOffset << ".");

        m_maxGrantedIdx = grantOffset;

        uint8_t prio = homaHeader.GetPrio();
        NS_LOG_LOGIC("HomaOutboundMsg (" << this << ") is setting priority to " << (uint16_t)prio
                                         << ".");
        m_prio = prio;
        m_prioSetByReceiver = true;
        UpdateRemainingFromGrant();
    }
}

void
HomaOutboundMsg::HandleAck(const HomaHeader& homaHeader)
{
    NS_LOG_FUNCTION(this << homaHeader);

    NS_ASSERT(homaHeader.GetFlags() & HomaHeader::Flags_t::ACK);

    NS_ASSERT(homaHeader.GetPktOffset() == this->GetMsgSizePkts());
    // This also advances every elapsed 10us window, including idle windows,
    // before min_bw is reported by the ACK handler.
    NoteDeliveredBytes(m_remainingBytes);
    m_remainingBytes = 0;
}

double
HomaOutboundMsg::GetMinBw() const
{
    return m_minBw;
}

void
HomaOutboundMsg::UpdateRemainingFromGrant()
{
    // Receivers keep ~1 BDP in flight, so delivered ≈ (grant+1-BDP)*MSS.
    // That estimate can exceed msgSize (last packet < MSS). Unsigned remaining
    // must saturate at 0; wrapping would make SRPT park an almost-done message.
    uint64_t oldRemaining = m_remainingBytes;
    uint32_t bdp = m_homa->GetBdp();
    uint32_t deliveredPkts =
        (m_maxGrantedIdx + 1 > bdp) ? (m_maxGrantedIdx + 1 - bdp) : 0;
    uint64_t deliveredBytes =
        static_cast<uint64_t>(deliveredPkts) * m_maxPayloadSize;
    m_remainingBytes = (deliveredBytes >= m_msgSizeBytes)
                           ? 0
                           : m_msgSizeBytes - deliveredBytes;
    NS_ASSERT_MSG(m_remainingBytes <= m_msgSizeBytes,
                  "Homa outbound remaining bytes exceeded message size");
    if (oldRemaining >= m_remainingBytes)
    {
        NoteDeliveredBytes(oldRemaining - m_remainingBytes);
    }
}

void
HomaOutboundMsg::NoteDeliveredBytes(uint64_t bytes)
{
    // Credit the newly observed delivery before sampling. In particular, the
    // final ACK must include the remaining bytes in the last bandwidth sample.
    m_winAckBytes += bytes;
    AdvanceBandwidthSamples();
}

void
HomaOutboundMsg::AdvanceBandwidthSamples()
{
    double currUs = (Simulator::Now() - m_startTime).GetSeconds() * 1000000.0;
    double elapsedUs = currUs - m_prevTimeUs;
    if (elapsedUs >= 10.0)
    {
        double linkMbps = m_homa->GetLinkRateMbps();
        // Replay the gap as consecutive 10us EWMA windows at the gap's mean
        // rate, matching the timer-driven TCP sampler. A single step over the
        // whole gap would forgive genuine starvation (one 0.1-weight sample
        // for an arbitrarily long stall); per-window replay decays through
        // it, while the mean rate avoids manufacturing artificial dips when
        // grants or ACKs are merely sparse. k equal-sample EWMA steps
        // converge monotonically, so the closed form below also yields the
        // trajectory minimum at its endpoint.
        uint64_t k = static_cast<uint64_t>(elapsedUs / 10.0);
        double mean = (m_winAckBytes * 8.0 / linkMbps) / (k * 10.0);
        double decay = std::pow(0.9, static_cast<double>(k));
        m_bw = decay * m_bw + (1.0 - decay) * mean;
        m_minBw = std::min(m_minBw, m_bw);
        m_prevTimeUs += k * 10.0;
        m_winAckBytes = 0;
    }
}

Ptr<Packet>
HomaOutboundMsg::GenerateBusy(uint16_t targetTxMsgId)
{
    NS_LOG_FUNCTION(this << targetTxMsgId);

    uint16_t pktOffset;
    if (!m_pktTxQ.empty())
    {
        pktOffset = m_pktTxQ.top();
    }
    else
    {
        pktOffset = this->GetMsgSizePkts();
    }

    HomaHeader homaHeader;
    homaHeader.SetSrcPort(m_sport);
    homaHeader.SetDstPort(m_dport);
    homaHeader.SetTxMsgId(targetTxMsgId);
    homaHeader.SetMsgSize(m_msgSizeBytes);
    homaHeader.SetPktOffset(pktOffset);
    homaHeader.SetGrantOffset(m_maxGrantedIdx);
    homaHeader.SetPrio(m_prio);
    homaHeader.SetPayloadSize(0);
    homaHeader.SetFlags(HomaHeader::Flags_t::BUSY);

    Ptr<Packet> busyPacket = Create<Packet>();
    busyPacket->AddHeader(homaHeader);

    SocketIpTosTag ipTosTag;
    ipTosTag.SetTos(0); // Busy packets have the highest priority
    // This packet may already have a SocketIpTosTag (see HomaSocket)
    busyPacket->ReplacePacketTag(ipTosTag);

    return busyPacket;
}

void
HomaOutboundMsg::ExpireRtxTimeout(uint16_t lastRtxGrntIdx)
{
    NS_LOG_FUNCTION(this << lastRtxGrntIdx);

    if (m_remainingBytes == 0) // Fully delivered (ACK received)
    {
        return;
    }

    if (lastRtxGrntIdx < m_maxGrantedIdx)
    {
        // Grants progressed since the timer was set: the message is alive.
        m_numRtxWithoutProgress = 0;
    }
    else if (m_numRtxWithoutProgress < m_homa->GetMaxNumRtxPerMsg())
    {
        /*
         * No grant progress. Blind retransmission is a last resort reserved
         * for FULLY-GRANTED messages with an empty TX queue: everything was
         * sent, nothing more will ever be granted, and no ACK came back --
         * data (or the ACK) must have been lost. This covers the case where
         * the receiver has no state at all (e.g. an entire unscheduled mouse
         * lost in the network) and hence can never RESEND. Partially-granted
         * messages are the receiver's job to repair (RESENDs); their grant
         * stalls at high load are ordinary queueing, and re-sending their
         * window here would only add duplicate load.
         */
        bool fullyGranted = m_maxGrantedIdx + 1 >= this->GetMsgSizePkts();
        if (fullyGranted)
        {
            if (m_pktTxQ.empty())
            {
                /*
                 * Probe with a SINGLE packet instead of replaying the whole
                 * message. One arriving data packet is enough to (re)create
                 * the receiver's inbound state, after which the receiver's
                 * own hole-RESEND machinery requests exactly the packets it
                 * is actually missing. Replaying everything here injected
                 * thousands of duplicates per event at high load, since the
                 * receiver usually already holds most of the message.
                 */
                uint16_t maxIdx =
                    std::min(m_maxGrantedIdx, (uint16_t)(this->GetMsgSizePkts() - 1));
                m_pktTxQ.push(maxIdx);
                NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                            << " HomaOutboundMsg (" << this << ", " << m_saddr << ":" << m_sport
                            << " -> " << m_daddr << ":" << m_dport << ", " << m_msgSizeBytes
                            << " bytes) rtx timeout: re-queueing pkt " << maxIdx
                            << " as a blind retransmission probe (attempt "
                            << m_numRtxWithoutProgress + 1 << ").");
                m_homa->KickSendScheduler();

                // Strikes count only actual blind-retransmission rounds
                // (everything sent, nothing granted-and-pending, no ACK).
                // A fully-granted message whose TX queue is still draining
                // is just parked behind the sender's own SRPT scheduler --
                // grant progress is impossible for it by definition, so
                // striking it per tick would expire ANY message that waits
                // more than MaxRtxCnt timeouts for its turn to transmit,
                // silently dropping it with no FCT sample.
                m_numRtxWithoutProgress++;
            }
        }
    }
    else
    {
        NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                    << " HomaOutboundMsg (" << this << ") has timed-out after "
                    << m_numRtxWithoutProgress << " retransmission attempts.");
        m_isExpired = true;
        return;
    }

    m_rtxEvent = Simulator::Schedule(m_homa->GetOutboundRtxTimeout(),
                                     &HomaOutboundMsg::ExpireRtxTimeout,
                                     this,
                                     m_maxGrantedIdx);
}

/******************************************************************************/

const uint16_t HomaSendScheduler::MAX_N_MSG = 255;

TypeId
HomaSendScheduler::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaSendScheduler").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

HomaSendScheduler::HomaSendScheduler(Ptr<HomaL4Protocol> homaL4Protocol)
    : m_homa(homaL4Protocol)
{
    NS_LOG_FUNCTION(this);

    // Initially, all the txMsgId values between 0 and MAX_N_MSG are free
    m_txMsgIdFreeList.resize(MAX_N_MSG);
    std::iota(m_txMsgIdFreeList.begin(), m_txMsgIdFreeList.end(), 0);
}

HomaSendScheduler::~HomaSendScheduler()
{
    NS_LOG_FUNCTION(this);

    std::size_t numIncmpltMsg = m_outboundMsgs.size();
    if (numIncmpltMsg > 0)
    {
        NS_LOG_ERROR("ERROR: HomaSendScheduler (" << this << ") couldn't completely deliver "
                                                  << numIncmpltMsg << " outbound messages!");
    }
}

/*
 * This method is called upon receiving a new message from the application
 * layer. It inserts the message into the list of pending outbound messages
 * and updates the scheduler's state accordingly.
 */
int
HomaSendScheduler::ScheduleNewMsg(Ptr<HomaOutboundMsg> outMsg)
{
    NS_LOG_FUNCTION(this << outMsg);

    uint16_t txMsgId;
    if (!m_txMsgIdFreeList.empty())
    {
        // Assign a unique txMsgId which will persist while the message lasts
        txMsgId = m_txMsgIdFreeList.front();
        NS_LOG_LOGIC("HomaSendScheduler allocating txMsgId: " << txMsgId);
        m_txMsgIdFreeList.pop_front();

        m_outboundMsgs[txMsgId] = outMsg;

        // Arm the retransmission timer for this message. Without this the
        // ExpireRtxTimeout handler never runs (it only reschedules itself)
        // and a message that loses packets is silently stuck forever.
        outMsg->SetRtxEvent(Simulator::Schedule(m_homa->GetOutboundRtxTimeout(),
                                                &HomaOutboundMsg::ExpireRtxTimeout,
                                                outMsg,
                                                outMsg->GetMaxGrantedIdx()));

        /*
         * HomaSendScheduler can send a packet if it hasn't done so recently.
         * Otherwise a txEvent should already be scheduled which iterates
         * over m_outboundMsgs to decide which packet to send next.
         */
        if (m_txEvent.IsExpired())
        {
            m_txEvent = Simulator::Schedule(m_homa->GetTimeToDrainTxQueue(),
                                            &HomaSendScheduler::TxDataPacket,
                                            this);
        }
    }
    else
    {
        NS_LOG_ERROR(Simulator::Now().GetNanoSeconds()
                     << " Error: HomaSendScheduler (" << this
                     << ") could not allocate a new txMsgId for message (" << outMsg << ")");
        return -1;
    }
    return (int)txMsgId;
}

/*
 * This method determines the txMsgId of the highest priority message that is
 * ready to send some packets into the network, ie. the message with the
 * smallest remaining bytes that has a granted but untransmitted packet.
 */
bool
HomaSendScheduler::GetNextMsgId(uint16_t& txMsgId)
{
    NS_LOG_FUNCTION(this);

    std::list<uint16_t> expiredMsgIds;
    uint64_t minRemainingBytes = std::numeric_limits<uint64_t>::max();
    uint16_t pktOffset;
    bool msgSelected = false;

    for (auto& it : m_outboundMsgs)
    {
        Ptr<HomaOutboundMsg> currentMsg = it.second;
        NS_ASSERT_MSG(currentMsg->GetRemainingBytes() <= currentMsg->GetMsgSizeBytes(),
                      "Invalid Homa SRPT key: remaining bytes exceed message size");

        if (!currentMsg->IsExpired())
        {
            uint64_t curRemainingBytes = currentMsg->GetRemainingBytes();
            if (curRemainingBytes < minRemainingBytes)
            {
                // Accept the current msg if it has a granted but untransmitted packet
                if (currentMsg->GetNextPktOffset(pktOffset))
                {
                    txMsgId = it.first;
                    minRemainingBytes = curRemainingBytes;
                    msgSelected = true;
                }
            }
        }
        else // Expired messages should be removed from the state
        {
            expiredMsgIds.push_back(it.first);
        }
    }

    /*
     * Expired messages are removed only after the loop above finishes,
     * because ClearStateForMsg erases elements of m_outboundMsgs which
     * would invalidate the iterator.
     */
    for (const auto& expiredTxMsgId : expiredMsgIds)
    {
        this->ClearStateForMsg(expiredTxMsgId);
    }

    return msgSelected;
}

bool
HomaSendScheduler::GetNextPktOfMsg(uint16_t txMsgId, Ptr<Packet>& p)
{
    NS_LOG_FUNCTION(this << txMsgId);

    uint16_t pktOffset;
    Ptr<HomaOutboundMsg> candidateMsg = m_outboundMsgs[txMsgId];

    if (candidateMsg->GetNextPktOffset(pktOffset))
    {
        p = candidateMsg->RemoveNextPktFromTxQ(pktOffset);

        HomaHeader homaHeader;
        homaHeader.SetDstPort(candidateMsg->GetDstPort());
        homaHeader.SetSrcPort(candidateMsg->GetSrcPort());
        homaHeader.SetTxMsgId(txMsgId);
        homaHeader.SetFlags(HomaHeader::Flags_t::DATA);
        homaHeader.SetMsgSize(candidateMsg->GetMsgSizeBytes());
        homaHeader.SetPktOffset(pktOffset);
        homaHeader.SetGrantOffset(candidateMsg->GetMaxGrantedIdx()); // For monitoring purposes
        homaHeader.SetPayloadSize(p->GetSize());

        /*
         * The actual priority of the packet is carried on a SocketIpTosTag,
         * so that PfifoHomaQueueDisc in the network can classify packets
         * into priority bands via the IP TOS field. The priority field on
         * the Homa header of a data packet is just for monitoring; on
         * control packets it signals the receiver-requested priority.
         */
        SocketIpTosTag ipTosTag;
        ipTosTag.SetTos(candidateMsg->GetPrio(pktOffset));
        // This packet may already have a SocketIpTosTag (see HomaSocket)
        p->ReplacePacketTag(ipTosTag);

        homaHeader.SetPrio(candidateMsg->GetPrio(pktOffset));

        p->AddHeader(homaHeader);
        NS_LOG_DEBUG(Simulator::Now().GetNanoSeconds()
                     << " HomaL4Protocol sending: " << p->ToString());

        return true;
    }
    return false;
}

/*
 * This method is called either when a new packet to send is found after an
 * idle time period, or when the serialization of previous packets finishes.
 * This allows HomaSendScheduler to choose the most recent highest priority
 * packet just before sending it.
 */
void
HomaSendScheduler::TxDataPacket()
{
    NS_LOG_FUNCTION(this);

    NS_ASSERT(m_txEvent.IsExpired());

    Time timeToDrainTxQ = m_homa->GetTimeToDrainTxQueue();
    if (timeToDrainTxQ != Time(0))
    {
        m_txEvent =
            Simulator::Schedule(timeToDrainTxQ, &HomaSendScheduler::TxDataPacket, this);
        return;
    }

    uint16_t nextTxMsgID;
    Ptr<Packet> p;
    if (this->GetNextMsgId(nextTxMsgID))
    {
        [[maybe_unused]] bool pktFound = this->GetNextPktOfMsg(nextTxMsgID, p);
        NS_ASSERT(pktFound);

        NS_LOG_LOGIC("HomaSendScheduler (" << this << ") will transmit a packet from msg "
                                           << nextTxMsgID);

        m_homa->SendDown(p,
                         m_outboundMsgs[nextTxMsgID]->GetSrcAddress(),
                         m_outboundMsgs[nextTxMsgID]->GetDstAddress(),
                         m_outboundMsgs[nextTxMsgID]->GetRoute());

        m_txEvent = Simulator::Schedule(m_homa->GetTimeToDrainTxQueue(),
                                        &HomaSendScheduler::TxDataPacket,
                                        this);
    }
    else
    {
        NS_LOG_LOGIC("HomaSendScheduler doesn't have any packet to send!");
    }
}

void
HomaSendScheduler::KickTx()
{
    NS_LOG_FUNCTION(this);

    if (m_txEvent.IsExpired())
    {
        m_txEvent = Simulator::Schedule(m_homa->GetTimeToDrainTxQueue(),
                                        &HomaSendScheduler::TxDataPacket,
                                        this);
    }
}

/*
 * This method is called when a control packet is received that interests an
 * outbound message.
 */
void
HomaSendScheduler::CtrlPktRecvdForOutboundMsg(const Ipv4Header& ipv4Header,
                                              const HomaHeader& homaHeader)
{
    NS_LOG_FUNCTION(this << ipv4Header << homaHeader);

    uint16_t targetTxMsgId = homaHeader.GetTxMsgId();
    if (m_outboundMsgs.find(targetTxMsgId) == m_outboundMsgs.end())
    {
        NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                    << " HomaSendScheduler (" << this << ") received a "
                    << HomaHeader::FlagsToString(homaHeader.GetFlags())
                    << " packet for an unknown txMsgId (" << targetTxMsgId << ").");
        return;
    }

    if (m_outboundMsgs[targetTxMsgId]->IsExpired())
    {
        NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                    << " HomaSendScheduler (" << this << ") received a "
                    << HomaHeader::FlagsToString(homaHeader.GetFlags())
                    << " packet for an expired txMsgId (" << targetTxMsgId << ").");
        this->ClearStateForMsg(targetTxMsgId);
        return;
    }

    Ptr<HomaOutboundMsg> targetMsg = m_outboundMsgs[targetTxMsgId];
    // Verify that the txMsgId indeed matches the 4 tuple
    NS_ASSERT((targetMsg->GetSrcAddress() == ipv4Header.GetDestination()) &&
              (targetMsg->GetDstAddress() == ipv4Header.GetSource()) &&
              (targetMsg->GetSrcPort() == homaHeader.GetDstPort()) &&
              (targetMsg->GetDstPort() == homaHeader.GetSrcPort()));

    uint8_t ctrlFlag = homaHeader.GetFlags();
    if (ctrlFlag & HomaHeader::Flags_t::GRANT)
    {
        targetMsg->HandleGrantOffset(homaHeader);
    }
    else if (ctrlFlag & HomaHeader::Flags_t::RESEND)
    {
        targetMsg->HandleGrantOffset(homaHeader);

        uint16_t nextTxMsgID;
        bool anySelectable = this->GetNextMsgId(nextTxMsgID);
        bool targetHasPriority =
            !anySelectable || nextTxMsgID == targetTxMsgId ||
            targetMsg->GetRemainingBytes() <=
                m_outboundMsgs[nextTxMsgID]->GetRemainingBytes();
        if (!targetHasPriority)
        {
            // A smaller selectable message has priority: answer BUSY
            // instead of retransmitting (paper Sec 3.7).
            //
            // Do not decide this from nextTxMsgID alone. Before the first
            // RESEND is queued, targetMsg has an empty TX queue and is
            // therefore ineligible for GetNextMsgId even if it has the
            // smallest remaining size. Treating that as "not highest
            // priority" stalls the target until the sender has no other
            // selectable work.
            NS_LOG_LOGIC("HomaSendScheduler (" << this << ") needs to send a BUSY packet for "
                                               << targetTxMsgId);
            NS_LOG_DEBUG("RESEND for " << targetMsg->GetSrcAddress() << ":"
                                       << targetMsg->GetSrcPort() << " -> "
                                       << targetMsg->GetDstAddress() << ":"
                                       << targetMsg->GetDstPort() << " pkt "
                                       << homaHeader.GetPktOffset()
                                       << " deferred with BUSY");

            m_homa->SendDown(targetMsg->GenerateBusy(targetTxMsgId),
                             targetMsg->GetSrcAddress(),
                             targetMsg->GetDstAddress(),
                             targetMsg->GetRoute());
        }
        else
        {
            // This message IS what the sender would transmit next (or
            // nothing else is selectable at all): the receiver's timeout
            // says its packets went missing, so re-queue them.
            targetMsg->HandleResend(homaHeader);
            NS_LOG_DEBUG("RESEND for " << targetMsg->GetSrcAddress() << ":"
                                       << targetMsg->GetSrcPort() << " -> "
                                       << targetMsg->GetDstAddress() << ":"
                                       << targetMsg->GetDstPort() << " pkt "
                                       << homaHeader.GetPktOffset()
                                       << " queued for retransmission");
        }
    }
    else if (ctrlFlag & HomaHeader::Flags_t::ACK)
    {
        NS_LOG_LOGIC("The HomaOutboundMsg (" << targetMsg << ") is fully delivered!");

        targetMsg->HandleAck(homaHeader); // Asserts some sanity checks
        // Sender-side completion: the full round trip is done, which is the
        // moment the TCP baselines stamp their FCT.
        m_homa->NotifyMsgAcked(targetMsg->GetMsgSizeBytes(),
                               targetMsg->GetSrcAddress(),
                               targetMsg->GetDstAddress(),
                               targetMsg->GetSrcPort(),
                               targetMsg->GetDstPort(),
                               targetMsg->GetMinBw());
        this->ClearStateForMsg(targetTxMsgId);
    }
    else
    {
        NS_LOG_ERROR("ERROR: HomaSendScheduler ("
                     << this << ") has received an unexpected control packet ("
                     << HomaHeader::FlagsToString(ctrlFlag) << ")");
        return;
    }

    /*
     * Since control packets may allow new packets to be sent, we should try
     * to transmit those packets.
     */
    if (m_txEvent.IsExpired())
    {
        m_txEvent = Simulator::Schedule(m_homa->GetTimeToDrainTxQueue(),
                                        &HomaSendScheduler::TxDataPacket,
                                        this);
    }
}

void
HomaSendScheduler::ClearStateForMsg(uint16_t txMsgId)
{
    NS_LOG_FUNCTION(this << txMsgId);

    Simulator::Cancel(m_outboundMsgs[txMsgId]->GetRtxEvent());
    m_outboundMsgs.erase(m_outboundMsgs.find(txMsgId));
    m_txMsgIdFreeList.push_back(txMsgId);
}

/******************************************************************************/

TypeId
HomaInboundMsg::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaInboundMsg").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

HomaInboundMsg::HomaInboundMsg(Ptr<Packet> p,
                               const Ipv4Header& ipv4Header,
                               const HomaHeader& homaHeader,
                               Ptr<Ipv4Interface> iface,
                               uint32_t mtuBytes,
                               uint16_t rttPackets,
                               bool memIsOptimized)
    : m_ipv4Header(ipv4Header),
      m_iface(iface),
      m_prio(0),
      m_currentlyScheduled(false),
      m_numRtxWithoutProgress(0),
      m_noProgressTicks(0)
{
    NS_LOG_FUNCTION(this);

    m_sport = homaHeader.GetSrcPort();
    m_dport = homaHeader.GetDstPort();
    m_txMsgId = homaHeader.GetTxMsgId();

    m_msgSizeBytes = homaHeader.GetMsgSize();
    uint32_t maxPayloadSize =
        std::min(mtuBytes - homaHeader.GetSerializedSize() - ipv4Header.GetSerializedSize(),
                 HomaL4Protocol::MAX_PAYLOAD_BYTES);
    m_msgSizePkts = m_msgSizeBytes / maxPayloadSize + (m_msgSizeBytes % maxPayloadSize != 0);

    uint32_t firstPktBytes = p->GetSize();
    m_remainingBytes = (firstPktBytes >= m_msgSizeBytes) ? 0 : m_msgSizeBytes - firstPktBytes;

    // Fill the packet buffer with placeholder (empty) packets
    for (uint16_t i = 0; i < m_msgSizePkts; i++)
    {
        if (memIsOptimized)
        {
            m_pktSizes.push_back(0);
        }
        else
        {
            m_packets.push_back(Create<Packet>());
        }
        m_receivedPackets.push_back(false);
    }

    uint16_t pktOffset = homaHeader.GetPktOffset();
    if (memIsOptimized)
    {
        m_pktSizes[pktOffset] = p->GetSize();
    }
    else
    {
        m_packets[pktOffset] = p;
    }
    m_receivedPackets[pktOffset] = true;

    // Unscheduled packets are considered already granted
    m_maxGrantedIdx = std::min((uint16_t)(rttPackets - 1), m_msgSizePkts);
    m_maxGrantableIdx = m_maxGrantedIdx + 1; // 1 data pkt is already received
    m_lastRtxGrntIdx = m_maxGrantableIdx;
    m_lastRtxRemainingBytes = m_remainingBytes;
}

HomaInboundMsg::~HomaInboundMsg()
{
    NS_LOG_FUNCTION(this);
}

uint64_t
HomaInboundMsg::GetRemainingBytes() const
{
    return m_remainingBytes;
}

Ipv4Address
HomaInboundMsg::GetSrcAddress() const
{
    return m_ipv4Header.GetSource();
}

Ipv4Address
HomaInboundMsg::GetDstAddress() const
{
    return m_ipv4Header.GetDestination();
}

uint16_t
HomaInboundMsg::GetSrcPort() const
{
    return m_sport;
}

uint16_t
HomaInboundMsg::GetDstPort() const
{
    return m_dport;
}

uint16_t
HomaInboundMsg::GetTxMsgId() const
{
    return m_txMsgId;
}

Ipv4Header
HomaInboundMsg::GetIpv4Header() const
{
    return m_ipv4Header;
}

Ptr<Ipv4Interface>
HomaInboundMsg::GetIpv4Interface() const
{
    return m_iface;
}

/*
 * Retransmission events are handled by the HomaRecvScheduler, but the
 * corresponding EventId of a message is kept within the message itself.
 */
void
HomaInboundMsg::SetRtxEvent(EventId rtxEvent)
{
    m_rtxEvent = rtxEvent;
}

EventId
HomaInboundMsg::GetRtxEvent() const
{
    return m_rtxEvent;
}

uint16_t
HomaInboundMsg::GetMaxGrantableIdx() const
{
    return m_maxGrantableIdx;
}

uint16_t
HomaInboundMsg::GetMaxGrantedIdx() const
{
    return m_maxGrantedIdx;
}

void
HomaInboundMsg::SetLastRtxGrntIdx(uint16_t lastRtxGrntIdx)
{
    m_lastRtxGrntIdx = lastRtxGrntIdx;
}

uint16_t
HomaInboundMsg::GetLastRtxGrntIdx() const
{
    return m_lastRtxGrntIdx;
}

bool
HomaInboundMsg::IsFullyGranted() const
{
    return m_maxGrantedIdx >= m_msgSizePkts - 1;
}

bool
HomaInboundMsg::IsGrantable() const
{
    return m_maxGrantedIdx < m_maxGrantableIdx;
}

bool
HomaInboundMsg::IsFullyReceived() const
{
    return std::all_of(m_receivedPackets.begin(), m_receivedPackets.end(), [](bool v) {
        return v;
    });
}

bool
HomaInboundMsg::IsCurrentlyScheduled() const
{
    return m_currentlyScheduled;
}

void
HomaInboundMsg::SetCurrentlyScheduled(bool currentlyScheduled)
{
    m_currentlyScheduled = currentlyScheduled;
}

uint16_t
HomaInboundMsg::GetNumRtxWithoutProgress() const
{
    return m_numRtxWithoutProgress;
}

void
HomaInboundMsg::IncrNumRtxWithoutProgress()
{
    m_numRtxWithoutProgress++;
}

void
HomaInboundMsg::ResetNumRtxWithoutProgress()
{
    m_numRtxWithoutProgress = 0;
}

uint16_t
HomaInboundMsg::GetNoProgressTicks() const
{
    return m_noProgressTicks;
}

void
HomaInboundMsg::IncrNoProgressTicks()
{
    m_noProgressTicks++;
}

void
HomaInboundMsg::ResetNoProgressTicks()
{
    m_noProgressTicks = 0;
}

void
HomaInboundMsg::SetLastRtxRemainingBytes(uint64_t remainingBytes)
{
    m_lastRtxRemainingBytes = remainingBytes;
}

uint64_t
HomaInboundMsg::GetLastRtxRemainingBytes() const
{
    return m_lastRtxRemainingBytes;
}

/*
 * This method updates the state of an inbound message upon receipt of a
 * data packet.
 */
void
HomaInboundMsg::ReceiveDataPacket(Ptr<Packet> p, uint16_t pktOffset)
{
    NS_LOG_FUNCTION(this << p << pktOffset);

    if (!m_receivedPackets[pktOffset])
    {
        if (!m_pktSizes.empty())
        {
            m_pktSizes[pktOffset] = p->GetSize();
        }
        else
        {
            m_packets[pktOffset] = p;
        }
        m_receivedPackets[pktOffset] = true;

        uint32_t pktBytes = p->GetSize();
        if (m_remainingBytes >= pktBytes)
        {
            m_remainingBytes -= pktBytes;
        }
        else
        {
            m_remainingBytes = 0;
        }
        /*
         * Since a packet has arrived, a new packet is allowed in flight for
         * this message so that bytes in flight stay constant. It is up to
         * the HomaRecvScheduler to decide whether to actually send a Grant.
         */
        m_maxGrantableIdx++;
    }
    else
    {
        NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                    << " HomaInboundMsg (" << this << ") has received a packet for offset "
                    << pktOffset << " which was already received.");
    }
}

Ptr<Packet>
HomaInboundMsg::GetReassembledMsg() const
{
    NS_LOG_FUNCTION(this);

    if (!m_pktSizes.empty())
    {
        uint32_t msgSize = 0;
        for (std::size_t i = 0; i < m_msgSizePkts; i++)
        {
            NS_ASSERT_MSG(m_receivedPackets[i],
                          "ERROR: HomaRecvScheduler is trying to reassemble an incomplete msg!");
            msgSize += m_pktSizes[i];
        }

        return Create<Packet>(msgSize);
    }

    Ptr<Packet> completeMsg = Create<Packet>();
    for (std::size_t i = 0; i < m_msgSizePkts; i++)
    {
        NS_ASSERT_MSG(m_receivedPackets[i],
                      "ERROR: HomaRecvScheduler is trying to reassemble an incomplete msg!");
        completeMsg->AddAtEnd(m_packets[i]);
    }

    return completeMsg;
}

Ptr<Packet>
HomaInboundMsg::GenerateGrantOrAck(uint8_t grantedPrio, uint8_t pktTypeFlag)
{
    NS_LOG_FUNCTION(this << grantedPrio);
    NS_ASSERT(this->IsGrantable());
    NS_ASSERT_MSG((pktTypeFlag & HomaHeader::Flags_t::GRANT) ||
                      (pktTypeFlag & HomaHeader::Flags_t::ACK),
                  "GenerateGrantOrAck() can only be called to generate GRANT or ACK packets!");

    m_prio = grantedPrio; // Updated with the most recent granted priority value

    uint16_t ackNo = m_msgSizePkts;
    for (std::size_t i = 0; i < m_msgSizePkts; i++)
    {
        if (!m_receivedPackets[i])
        {
            ackNo = i; // The earliest un-received packet
            break;
        }
    }

    HomaHeader homaHeader;
    // Note we swap the src and dst port numbers for the reverse direction
    homaHeader.SetSrcPort(m_dport);
    homaHeader.SetDstPort(m_sport);
    homaHeader.SetTxMsgId(m_txMsgId);
    homaHeader.SetMsgSize(m_msgSizeBytes);
    homaHeader.SetPktOffset(ackNo);
    homaHeader.SetGrantOffset(m_maxGrantableIdx);
    homaHeader.SetPrio(m_prio);
    homaHeader.SetPayloadSize(0);
    homaHeader.SetFlags(pktTypeFlag);

    Ptr<Packet> p = Create<Packet>();
    p->AddHeader(homaHeader);

    SocketIpTosTag ipTosTag;
    ipTosTag.SetTos(0); // Grant packets have the highest priority
    // This packet may already have a SocketIpTosTag (see HomaSocket)
    p->ReplacePacketTag(ipTosTag);

    m_maxGrantedIdx = m_maxGrantableIdx;

    return p;
}

std::list<Ptr<Packet>>
HomaInboundMsg::GenerateResends(uint16_t maxRsndPktOffset, bool includeTail)
{
    NS_LOG_FUNCTION(this << maxRsndPktOffset << includeTail);

    std::list<Ptr<Packet>> rsndPkts;

    maxRsndPktOffset = std::min(maxRsndPktOffset, m_msgSizePkts);
    maxRsndPktOffset = std::min(maxRsndPktOffset, m_maxGrantedIdx);

    // Only re-request HOLES: gaps strictly below the highest offset
    // received so far. A hole is real evidence of loss (a later packet
    // made it, an earlier one didn't). Granted-but-missing packets ABOVE
    // the highest received offset are usually just not transmitted yet
    // (parked behind the sender's own SRPT choice) or in flight right
    // now; re-requesting them races with their own arrival and makes the
    // sender re-inject a full BDP of duplicates per false alarm. They are
    // re-requested only via includeTail after prolonged total silence.
    uint16_t highestReceived = 0;
    for (uint16_t i = 0; i < m_msgSizePkts; ++i)
    {
        if (m_receivedPackets[i])
        {
            highestReceived = i + 1; // exclusive bound
        }
    }
    uint16_t rsndBound = includeTail ? maxRsndPktOffset
                                     : std::min(maxRsndPktOffset, highestReceived);

    for (uint16_t i = 0; i < rsndBound; ++i)
    {
        if (!m_receivedPackets[i])
        {
            NS_LOG_DEBUG("Requesting RESEND for " << m_ipv4Header.GetSource() << ":" << m_sport
                                                  << " -> " << m_ipv4Header.GetDestination() << ":"
                                                  << m_dport << " pkt " << i);
            HomaHeader homaHeader;
            // Note we swap the src and dst port numbers for the reverse direction
            homaHeader.SetSrcPort(m_dport);
            homaHeader.SetDstPort(m_sport);
            homaHeader.SetTxMsgId(m_txMsgId);
            homaHeader.SetMsgSize(m_msgSizeBytes);
            homaHeader.SetPktOffset(i);
            homaHeader.SetGrantOffset(m_maxGrantedIdx);
            homaHeader.SetPrio(m_prio);
            homaHeader.SetPayloadSize(0);
            homaHeader.SetFlags(HomaHeader::Flags_t::RESEND);

            Ptr<Packet> p = Create<Packet>();
            p->AddHeader(homaHeader);

            SocketIpTosTag ipTosTag;
            ipTosTag.SetTos(0); // Resend packets have the highest priority
            // This packet may already have a SocketIpTosTag (see HomaSocket)
            p->ReplacePacketTag(ipTosTag);

            rsndPkts.push_back(p);
        }
    }

    return rsndPkts;
}

/******************************************************************************/

TypeId
HomaRecvScheduler::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaRecvScheduler").SetParent<Object>().SetGroupName("Internet");
    return tid;
}

HomaRecvScheduler::HomaRecvScheduler(Ptr<HomaL4Protocol> homaL4Protocol)
    : m_homa(homaL4Protocol)
{
    NS_LOG_FUNCTION(this);
}

HomaRecvScheduler::~HomaRecvScheduler()
{
    NS_LOG_FUNCTION(this);

    std::size_t numIncmpltMsg = m_inboundMsgs.size();
    if (numIncmpltMsg > 0)
    {
        NS_LOG_ERROR("ERROR: HomaRecvScheduler (" << this << ") couldn't completely deliver "
                                                  << numIncmpltMsg << " active inbound messages!");
    }
}

void
HomaRecvScheduler::ReceivePacket(Ptr<Packet> packet,
                                 const Ipv4Header& ipv4Header,
                                 const HomaHeader& homaHeader,
                                 Ptr<Ipv4Interface> interface)
{
    NS_LOG_FUNCTION(this << packet << ipv4Header << homaHeader);

    uint8_t rxFlag = homaHeader.GetFlags();
    if (rxFlag & HomaHeader::Flags_t::DATA)
    {
        this->ReceiveDataPacket(packet, ipv4Header, homaHeader, interface);
        // The sender is not busy since it is able to send data packets
        m_busySenders.erase(ipv4Header.GetSource().Get());
    }
    else if (rxFlag & HomaHeader::Flags_t::BUSY)
    {
        /*
         * BUSY resets the rtx strikes of every inbound message from this
         * sender: it proves the sender is alive AND still holds state for
         * its parked messages, so none of them should be struck out.
         *
         * Deliberately, DATA does NOT reset strikes. A "zombie" inbound
         * message -- born when a straggler duplicate arrives after the
         * original message completed and its state was cleared -- has a
         * sender with NO state for it: its RESENDs get pure silence (the
         * sender ignores unknown txMsgIds, it doesn't even answer BUSY).
         * If unrelated DATA from that sender kept resetting the zombie's
         * strikes, the zombie would sit in the SRPT list for seconds,
         * pinning an overcommit slot and blocking this sender's REAL
         * messages from being granted (observed as elephants at 9x ideal
         * at moderate load). With BUSY-only resets, a zombie accumulates
         * its 5 unanswered-RESEND strikes and is cleared within ~1ms,
         * while a genuinely parked message stays protected because its
         * sender answers every RESEND round with BUSY.
         */
        m_busySenders[ipv4Header.GetSource().Get()] = Simulator::Now();
        this->ResetRtxStrikesForSender(ipv4Header.GetSource());
    }

    this->SendAppropriateGrants();
}

bool
HomaRecvScheduler::SenderIsBusy(uint32_t senderIp)
{
    auto it = m_busySenders.find(senderIp);
    if (it == m_busySenders.end())
    {
        return false;
    }
    // See the header comment: expiring the mark breaks the idle-network
    // deadlock where neither RESENDs nor GRANTs would ever be sent again.
    if (Simulator::Now() - it->second > 3 * m_homa->GetInboundRtxTimeout())
    {
        m_busySenders.erase(it);
        return false;
    }
    return true;
}

void
HomaRecvScheduler::ResetRtxStrikesForSender(Ipv4Address senderAddress)
{
    for (auto& inboundMsg : m_inboundMsgs)
    {
        if (inboundMsg->GetSrcAddress() == senderAddress)
        {
            inboundMsg->ResetNumRtxWithoutProgress();
        }
    }
}

void
HomaRecvScheduler::ReceiveDataPacket(Ptr<Packet> packet,
                                     const Ipv4Header& ipv4Header,
                                     const HomaHeader& homaHeader,
                                     Ptr<Ipv4Interface> interface)
{
    NS_LOG_FUNCTION(this << ipv4Header << homaHeader);

    Ptr<Packet> cp = packet->Copy();
    Ptr<HomaInboundMsg> inboundMsg;

    int msgIdx = -1;
    if (this->GetInboundMsg(ipv4Header, homaHeader, msgIdx))
    {
        NS_ASSERT(msgIdx >= 0);
        inboundMsg = m_inboundMsgs[msgIdx];
        inboundMsg->ReceiveDataPacket(cp, homaHeader.GetPktOffset());
    }
    else
    {
        /*
         * Straggler DATA for a message that already completed: a late
         * duplicate still in flight, or the sender's blind rtx probe after
         * its ACK got lost. Re-ACK it and drop it. Re-creating inbound
         * state here would spawn a "zombie" message that can never finish
         * (the sender has freed its side), which then lingers in the SRPT
         * list for seconds soaking up grants, an overcommit slot, and the
         * one-grant-per-sender budget of its sender's real messages.
         */
        auto msgKey = std::make_tuple(ipv4Header.GetSource().Get(),
                                      homaHeader.GetSrcPort(),
                                      homaHeader.GetDstPort(),
                                      homaHeader.GetTxMsgId());
        if (m_completedMsgs.find(msgKey) != m_completedMsgs.end())
        {
            HomaHeader homah;
            Ipv4Header ipv4h;
            uint32_t maxPayload =
                std::min(m_homa->GetMtu() - homah.GetSerializedSize() - ipv4h.GetSerializedSize(),
                         HomaL4Protocol::MAX_PAYLOAD_BYTES);
            uint32_t msgSizeBytes = homaHeader.GetMsgSize();
            uint16_t msgSizePkts =
                msgSizeBytes / maxPayload + (msgSizeBytes % maxPayload != 0);

            HomaHeader ackHeader;
            // Src and dst ports are swapped for the reverse direction
            ackHeader.SetSrcPort(homaHeader.GetDstPort());
            ackHeader.SetDstPort(homaHeader.GetSrcPort());
            ackHeader.SetTxMsgId(homaHeader.GetTxMsgId());
            ackHeader.SetMsgSize(msgSizeBytes);
            ackHeader.SetPktOffset(msgSizePkts); // Everything was received
            ackHeader.SetGrantOffset(msgSizePkts);
            ackHeader.SetPrio(0);
            ackHeader.SetPayloadSize(0);
            ackHeader.SetFlags(HomaHeader::Flags_t::ACK);

            Ptr<Packet> ackPacket = Create<Packet>();
            ackPacket->AddHeader(ackHeader);
            SocketIpTosTag ipTosTag;
            ipTosTag.SetTos(0); // Control packets get the highest priority
            ackPacket->ReplacePacketTag(ipTosTag);

            m_homa->SendDown(ackPacket, ipv4Header.GetDestination(), ipv4Header.GetSource());
            return;
        }

        inboundMsg = CreateObject<HomaInboundMsg>(cp,
                                                  ipv4Header,
                                                  homaHeader,
                                                  interface,
                                                  m_homa->GetMtu(),
                                                  m_homa->GetBdp(),
                                                  m_homa->MemIsOptimized());
        inboundMsg->SetRtxEvent(Simulator::Schedule(m_homa->GetInboundRtxTimeout(),
                                                    &HomaRecvScheduler::ExpireRtxTimeout,
                                                    this,
                                                    inboundMsg,
                                                    inboundMsg->GetMaxGrantedIdx()));
    }

    if (inboundMsg->IsFullyReceived())
    {
        NS_LOG_LOGIC("HomaInboundMsg ("
                     << inboundMsg
                     << ") is fully received. Forwarding the message to applications.");
        this->ForwardUp(inboundMsg, msgIdx);
    }
    else
    {
        this->ScheduleMsgAtIdx(inboundMsg, msgIdx);
    }
}

bool
HomaRecvScheduler::GetInboundMsg(const Ipv4Header& ipv4Header,
                                 const HomaHeader& homaHeader,
                                 int& msgIdx)
{
    NS_LOG_FUNCTION(this << ipv4Header << homaHeader);

    for (std::size_t i = 0; i < m_inboundMsgs.size(); ++i)
    {
        if (m_inboundMsgs[i]->GetSrcAddress() == ipv4Header.GetSource() &&
            m_inboundMsgs[i]->GetDstAddress() == ipv4Header.GetDestination() &&
            m_inboundMsgs[i]->GetSrcPort() == homaHeader.GetSrcPort() &&
            m_inboundMsgs[i]->GetDstPort() == homaHeader.GetDstPort() &&
            m_inboundMsgs[i]->GetTxMsgId() == homaHeader.GetTxMsgId())
        {
            NS_LOG_LOGIC("The HomaInboundMsg (" << m_inboundMsgs[i]
                                                << ") is found among the pending messages.");
            msgIdx = i;
            return true;
        }
    }

    NS_LOG_LOGIC("Incoming packet doesn't belong to a pending inbound message.");
    return false;
}

void
HomaRecvScheduler::ScheduleMsgAtIdx(Ptr<HomaInboundMsg> inboundMsg, int msgIdx)
{
    NS_LOG_FUNCTION(this << inboundMsg << msgIdx);

    if (msgIdx >= 0)
    {
        NS_LOG_LOGIC("The HomaInboundMsg (" << inboundMsg
                                            << ") is already an active message. Reordering it.");

        // Make sure the msgIdx matches inboundMsg
        Ptr<HomaInboundMsg> msgToReschedule = m_inboundMsgs[msgIdx];
        NS_ASSERT(msgToReschedule->GetSrcAddress() == inboundMsg->GetSrcAddress() &&
                  msgToReschedule->GetDstAddress() == inboundMsg->GetDstAddress() &&
                  msgToReschedule->GetSrcPort() == inboundMsg->GetSrcPort() &&
                  msgToReschedule->GetDstPort() == inboundMsg->GetDstPort() &&
                  msgToReschedule->GetTxMsgId() == inboundMsg->GetTxMsgId());

        m_inboundMsgs.erase(m_inboundMsgs.begin() + msgIdx);
    }

    // Keep the list sorted by remaining size (SRPT order)
    for (std::size_t i = 0; i < m_inboundMsgs.size(); ++i)
    {
        if (inboundMsg->GetRemainingBytes() < m_inboundMsgs[i]->GetRemainingBytes())
        {
            m_inboundMsgs.insert(m_inboundMsgs.begin() + i, inboundMsg);
            return;
        }
    }
    // The remaining size of the inboundMsg is larger than all the active messages
    m_inboundMsgs.push_back(inboundMsg);
}

void
HomaRecvScheduler::ForwardUp(Ptr<HomaInboundMsg> inboundMsg, int msgIdx)
{
    NS_LOG_FUNCTION(this << inboundMsg);

    m_homa->ForwardUp(inboundMsg->GetReassembledMsg(),
                      inboundMsg->GetIpv4Header(),
                      inboundMsg->GetSrcPort(),
                      inboundMsg->GetDstPort(),
                      inboundMsg->GetTxMsgId(),
                      inboundMsg->GetIpv4Interface());

    m_homa->SendDown(inboundMsg->GenerateGrantOrAck(m_homa->GetNumUnschedPrioBands(),
                                                    HomaHeader::Flags_t::ACK),
                     inboundMsg->GetDstAddress(),
                     inboundMsg->GetSrcAddress());

    // Remember this message as completed so straggler duplicates of it can
    // be re-ACKed instead of re-creating (zombie) inbound state.
    m_completedMsgs.insert(std::make_tuple(inboundMsg->GetSrcAddress().Get(),
                                           inboundMsg->GetSrcPort(),
                                           inboundMsg->GetDstPort(),
                                           inboundMsg->GetTxMsgId()));

    this->ClearStateForMsg(inboundMsg, msgIdx);
}

void
HomaRecvScheduler::ClearStateForMsg(Ptr<HomaInboundMsg> inboundMsg, int msgIdx)
{
    NS_LOG_FUNCTION(this << inboundMsg << msgIdx);

    Simulator::Cancel(inboundMsg->GetRtxEvent());

    if (msgIdx >= 0)
    {
        NS_ASSERT_MSG(m_inboundMsgs[msgIdx]->GetSrcAddress() == inboundMsg->GetSrcAddress() &&
                          m_inboundMsgs[msgIdx]->GetDstAddress() == inboundMsg->GetDstAddress() &&
                          m_inboundMsgs[msgIdx]->GetSrcPort() == inboundMsg->GetSrcPort() &&
                          m_inboundMsgs[msgIdx]->GetDstPort() == inboundMsg->GetDstPort() &&
                          m_inboundMsgs[msgIdx]->GetTxMsgId() == inboundMsg->GetTxMsgId(),
                      "State can not be cleared for HomaInboundMsg because the given msgIdx "
                      "is not consistent with the message itself!");

        NS_LOG_DEBUG("Erasing HomaInboundMsg ("
                     << inboundMsg << ") from the pending messages list of HomaRecvScheduler ("
                     << this << ").");

        m_inboundMsgs.erase(m_inboundMsgs.begin() + msgIdx);
    }
}

/*
 * This method is called every time a packet (DATA or BUSY) is received,
 * because both types of incoming packets may cause reordering of the active
 * messages list, which implies that a Grant might need to be sent. The
 * method loops over all pending messages and sends Grants to the grantable
 * ones, up to the overcommitment level.
 */
void
HomaRecvScheduler::SendAppropriateGrants()
{
    NS_LOG_FUNCTION(this);

    // The same sender can't be granted for multiple msgs at once
    std::unordered_set<uint32_t> grantedSenders;
    uint8_t grantingPrio = m_homa->GetNumUnschedPrioBands(); // Scheduled priorities start here
    uint8_t overcommitDue = m_homa->GetOvercommitLevel();

    for (auto& currentMsg : m_inboundMsgs)
    {
        currentMsg->SetCurrentlyScheduled(false);

        if (overcommitDue > 0)
        {
            grantingPrio = std::min(grantingPrio, (uint8_t)(m_homa->GetNumTotalPrioBands() - 1));

            Ipv4Address senderAddress = currentMsg->GetSrcAddress();
            if (!currentMsg->IsFullyGranted() &&
                grantedSenders.find(senderAddress.Get()) == grantedSenders.end())
            {
                if (!this->SenderIsBusy(senderAddress.Get()))
                {
                    if (currentMsg->IsGrantable())
                    {
                        m_homa->SendDown(currentMsg->GenerateGrantOrAck(grantingPrio,
                                                                        HomaHeader::Flags_t::GRANT),
                                         currentMsg->GetDstAddress(),
                                         senderAddress);
                        currentMsg->SetCurrentlyScheduled(true);
                    }

                    grantedSenders.insert(senderAddress.Get());
                }
                overcommitDue--;
                grantingPrio++;
            }
        }
    }
}

void
HomaRecvScheduler::ExpireRtxTimeout(Ptr<HomaInboundMsg> inboundMsg, uint16_t maxRsndPktOffset)
{
    NS_LOG_FUNCTION(this << inboundMsg << maxRsndPktOffset);

    if (inboundMsg->IsFullyReceived())
    {
        return;
    }

    // Create a dummy Homa header for msg lookup
    HomaHeader homaHeader;
    homaHeader.SetSrcPort(inboundMsg->GetSrcPort());
    homaHeader.SetDstPort(inboundMsg->GetDstPort());
    homaHeader.SetTxMsgId(inboundMsg->GetTxMsgId());
    int msgIdx = -1;
    if (this->GetInboundMsg(inboundMsg->GetIpv4Header(), homaHeader, msgIdx))
    {
        NS_ASSERT(msgIdx >= 0);
        if (inboundMsg->GetNumRtxWithoutProgress() >= m_homa->GetMaxNumRtxPerMsg())
        {
            NS_LOG_WARN(Simulator::Now().GetNanoSeconds()
                        << " Rtx Limit has been reached for the inbound Msg (" << inboundMsg
                        << ").");
            this->ClearStateForMsg(inboundMsg, msgIdx);
            return;
        }

        // Progress = any data arrived since the last expiry. Packets merely
        // in flight (deep queues at high load) keep making progress, so no
        // spurious RESENDs are generated for them; a truly stalled message
        // (a lost packet with nothing in flight behind it) shows none.
        bool dataProgress =
            inboundMsg->GetRemainingBytes() < inboundMsg->GetLastRtxRemainingBytes();
        bool senderBusy = this->SenderIsBusy(inboundMsg->GetSrcAddress().Get());

        if (dataProgress)
        {
            inboundMsg->ResetNoProgressTicks();
        }
        else
        {
            inboundMsg->IncrNoProgressTicks();
        }

        // RESEND only when data was actually expected but none arrived:
        // there are granted-but-missing packets and no progress was made.
        // This repairs unscheduled messages (mice) too, which the original
        // code never RESENDed; without it a mouse that loses a packet can
        // never complete. A message merely parked in the scheduler queue
        // (nothing granted outstanding) generates no RESENDs.
        //
        // Tolerance: RESENDs fire only from the SECOND consecutive silent
        // tick. At moderate load, granted packets can legitimately be in
        // flight for close to a full InbndRtxTimeout (fabric queueing, or a
        // sender-side SRPT preemption), and one false alarm makes the
        // sender re-inject the entire granted-but-missing range -- a BDP of
        // duplicate data per episode.
        bool sentResend = false;
        if (!dataProgress && !senderBusy && inboundMsg->GetNoProgressTicks() >= 2)
        {
            // Holes (real loss evidence) are re-requested from the second
            // silent tick; the tail above the highest received offset --
            // which is usually just parked or in flight at the sender --
            // only after a third consecutive silent tick.
            bool includeTail = inboundMsg->GetNoProgressTicks() >= 3;
            std::list<Ptr<Packet>> rsndPkts =
                inboundMsg->GenerateResends(maxRsndPktOffset, includeTail);
            sentResend = !rsndPkts.empty();
            if (sentResend)
            {
                NS_LOG_LOGIC(Simulator::Now().GetNanoSeconds()
                             << " Rtx Timer for an inbound Msg (" << inboundMsg
                             << ") expired with no progress. RESEND packets will be sent");
            }
            while (!rsndPkts.empty())
            {
                m_homa->SendDown(rsndPkts.front(),
                                 inboundMsg->GetDstAddress(),
                                 inboundMsg->GetSrcAddress());
                rsndPkts.pop_front();
            }
        }

        // Reschedule the next retransmission event for this message
        inboundMsg->SetRtxEvent(Simulator::Schedule(m_homa->GetInboundRtxTimeout(),
                                                    &HomaRecvScheduler::ExpireRtxTimeout,
                                                    this,
                                                    inboundMsg,
                                                    inboundMsg->GetMaxGrantedIdx()));

        // Update the progress markers for the next timeout event. Strikes
        // accumulate only when RESENDs were actually sent and ignored, so a
        // message parked in the scheduler queue (waiting for its SRPT turn,
        // with no data expected) is never struck out and cleared by mistake.
        uint16_t maxGrantableIdx = inboundMsg->GetMaxGrantableIdx();
        if (dataProgress || inboundMsg->GetLastRtxGrntIdx() < maxGrantableIdx)
        {
            inboundMsg->ResetNumRtxWithoutProgress();
        }
        else if (sentResend)
        {
            inboundMsg->IncrNumRtxWithoutProgress();
        }
        inboundMsg->SetLastRtxGrntIdx(maxGrantableIdx);
        inboundMsg->SetLastRtxRemainingBytes(inboundMsg->GetRemainingBytes());
    }
    else
    {
        NS_LOG_DEBUG(Simulator::Now().GetNanoSeconds()
                     << " Rtx Timer for an inbound Msg (" << inboundMsg
                     << ") expired, which doesn't exist any more.");
    }
}

} // namespace ns3
