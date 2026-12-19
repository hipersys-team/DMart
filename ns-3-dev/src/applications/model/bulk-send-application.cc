/*
 * Copyright (c) 2010 Georgia Institute of Technology
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: George F. Riley <riley@ece.gatech.edu>
 */

#include "bulk-send-application.h"

#include "ns3/boolean.h"
#include "ns3/double.h"
#include "ns3/edf-bid-predictor.h"
#include "ns3/enum.h"
#include "ns3/srpt-bid-predictor.h"
#include "ns3/tcp-socket-state.h"
#include "ns3/log.h"
#include "ns3/node.h"
#include "ns3/nstime.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket-factory.h"
#include "ns3/socket.h"
#include "ns3/tcp-socket-base.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/trace-source-accessor.h"
#include "ns3/uinteger.h"

#include <map>
#include <vector>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("BulkSendApplication");

NS_OBJECT_ENSURE_REGISTERED(BulkSendApplication);

namespace
{
// Flows of one coflow (same AppId) share a CoflowBidPredictor that knows all of
// the coflow's flows and bids SEBF-style on the bottleneck. Flows that set the
// predictor themselves (the paper's simulators do) are left alone; the others
// get one from this registry in DoInitialize, before any flow starts.
std::map<uint16_t, Ptr<CoflowBidPredictor>> g_dmartCoflowBidders;

Ptr<CoflowBidPredictor>
DmartCoflowBidder(uint16_t coflowId)
{
    auto it = g_dmartCoflowBidders.find(coflowId);
    if (it != g_dmartCoflowBidders.end())
    {
        return it->second;
    }
    Ptr<CoflowBidPredictor> bidder = CreateObject<CoflowBidPredictor>();
    Ptr<EdfBidPredictor> edf = CreateObject<EdfBidPredictor>();
    Ptr<SrptBidPredictor> srpt = CreateObject<SrptBidPredictor>();
    edf->PopulateTables("src/internet/model/dl_bid_strategy_0.csv");
    srpt->PopulateTables("src/internet/model/srpt_bid_strategy_1.csv");
    bidder->m_cflowedf_bidder = edf;
    bidder->m_cflowsrpt_bidder = srpt;
    g_dmartCoflowBidders[coflowId] = bidder;
    return bidder;
}
} // namespace

TypeId
BulkSendApplication::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::BulkSendApplication")
            .SetParent<SourceApplication>()
            .SetGroupName("Applications")
            .AddConstructor<BulkSendApplication>()
            //.AddAttribute("AppWeight",
            //              "The priority/weight of the application in NUM pricing system",
            //              UintegerValue(1),
            //              MakeUintegerAccessor(&BulkSendApplication::m_weight),
            //              MakeUintegerChecker<uint32_t>(1))
	    //.AddAttribute("AppWeight",
	    //              "The priority/weight of the application in NUM pricing system (vector of uint32_t)",
	    //              VectorValue(Empty<std::vector<uint32_t>>()),
	    //              MakeVectorAccessor(&BulkSendApplication::m_weights),
	    //              MakeVectorChecker<uint32_t>())
            .AddAttribute("Objective",
                          "What this flow wants from the network; selects the DMart bidding "
                          "policy. A DMart (TcpMarket) sender without an objective stops the "
                          "simulation with an error. Other stacks ignore it except for statistics.",
                          EnumValue(DMART_UNSET),
                          MakeEnumAccessor<DmartObjective>(&BulkSendApplication::SetObjective,
                                                           &BulkSendApplication::GetObjective),
                          MakeEnumChecker(DMART_MIN_BANDWIDTH, "MinBandwidth",
                                          DMART_LATENCY, "Latency",
                                          DMART_DEADLINE, "Deadline",
                                          DMART_COFLOW, "Coflow",
                                          DMART_BEST_EFFORT, "BestEffort",
                                          DMART_UNSET, "Unset"))
            .AddAttribute("Deadline",
                          "Deadline of a Deadline flow, in microseconds after the flow starts (0 = none).",
                          DoubleValue(0),
                          MakeDoubleAccessor(&BulkSendApplication::m_deadline),
                          MakeDoubleChecker<double>(0))
            .AddAttribute("FlowId",
                          "Flow id carried in the market header (unique per flow; 0 = let the "
                          "application number itself).",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_flowid),
                          MakeUintegerChecker<uint16_t>())
            .AddAttribute("AppId",
                          "Application id: the coflow id for Coflow flows (all flows of one coflow "
                          "share it); defaults to FlowId.",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_appid),
                          MakeUintegerChecker<uint16_t>())
            .AddAttribute("SloId",
                          "Which bidding-table set to use (suffix of *_bid_strategy_<id>.csv); 0 = the "
                          "default tables, other ids are written by bid_dp.py --mode slo.",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_sloid),
                          MakeUintegerChecker<uint16_t>())
            .AddAttribute("RegisterPrices",
                          "Record the clearing prices this flow observes (AITraces/maxbid-*.dat), "
                          "the input of the next bidding-policy refit.",
                          BooleanValue(true),
                          MakeBooleanAccessor(&BulkSendApplication::m_allow_register),
                          MakeBooleanChecker())
            .AddAttribute("NumHops",
                          "Switch hops on the flow's path (sizes the sender's initial burst).",
                          UintegerValue(2),
                          MakeUintegerAccessor(&BulkSendApplication::m_numhops),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("SrcHost",
                          "Source host index of a Coflow flow (coflow bottleneck accounting).",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_xsrc),
                          MakeUintegerChecker<uint32_t>())
            .AddAttribute("DstHost",
                          "Destination host index of a Coflow flow (coflow bottleneck accounting).",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_xdst),
                          MakeUintegerChecker<uint32_t>())
            .AddTraceSource("FlowStats",
                            "Fired once when the flow completes: flow id, deadline (us), FCT (us), "
                            "bytes, hops, app id, measured link share, objective code, SLO id.",
                            MakeTraceSourceAccessor(&BulkSendApplication::m_flowStatsTrace),
                            "ns3::TcpSocketBase::FlowStatTracedCallback")
            .AddAttribute("SendSize",
                          "The amount of data to send each time.",
                          UintegerValue(512),
                          MakeUintegerAccessor(&BulkSendApplication::m_sendSize),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("MaxBytes",
                          "The total number of bytes to send. "
                          "Once these bytes are sent, "
                          "no data  is sent again. The value zero means "
                          "that there is no limit.",
                          UintegerValue(0),
                          MakeUintegerAccessor(&BulkSendApplication::m_maxBytes),
                          MakeUintegerChecker<uint64_t>())
            .AddAttribute("Protocol",
                          "The type of protocol to use.",
                          TypeIdValue(TcpSocketFactory::GetTypeId()),
                          MakeTypeIdAccessor(&BulkSendApplication::m_tid),
                          MakeTypeIdChecker())
            .AddAttribute("EnableSeqTsSizeHeader",
                          "Add SeqTsSizeHeader to each packet",
                          BooleanValue(false),
                          MakeBooleanAccessor(&BulkSendApplication::m_enableSeqTsSizeHeader),
                          MakeBooleanChecker())
            .AddTraceSource("Tx",
                            "A new packet is sent",
                            MakeTraceSourceAccessor(&BulkSendApplication::m_txTrace),
                            "ns3::Packet::TracedCallback")
            .AddTraceSource("TxWithSeqTsSize",
                            "A new packet is created with SeqTsSizeHeader",
                            MakeTraceSourceAccessor(&BulkSendApplication::m_txTraceWithSeqTsSize),
                            "ns3::PacketSink::SeqTsSizeCallback")
            .AddTraceSource("TcpRetransmission",
                            "The TCP socket retransmitted a packet",
                            MakeTraceSourceAccessor(&BulkSendApplication::m_retransmissionTrace),
                            "ns3::TcpSocketBase::RetransmissionCallback");

    return tid;
}

BulkSendApplication::BulkSendApplication()
    : m_socket(nullptr),
      m_connected(false),
      m_totBytes(0),
      m_unsentPacket(nullptr)
{
    NS_LOG_FUNCTION(this);
}

BulkSendApplication::~BulkSendApplication()
{
    NS_LOG_FUNCTION(this);
}

void
BulkSendApplication::SetMaxBytes(uint64_t maxBytes)
{
    NS_LOG_FUNCTION(this << maxBytes);
    m_maxBytes = maxBytes;
}

Ptr<Socket>
BulkSendApplication::GetSocket() const
{
    NS_LOG_FUNCTION(this);
    return m_socket;
}

void
BulkSendApplication::DoDispose()
{
    NS_LOG_FUNCTION(this);

    m_socket = nullptr;
    m_unsentPacket = nullptr;
    // chain up
    Application::DoDispose();
}

// Application Methods
void
BulkSendApplication::SetObjective(DmartObjective objective)
{
    m_flowtype = static_cast<uint8_t>(objective);
    m_functype = static_cast<uint8_t>(objective);
}

DmartObjective
BulkSendApplication::GetObjective() const
{
    return static_cast<DmartObjective>(m_flowtype);
}

void
BulkSendApplication::ForwardFlowStats(uint16_t fid, double deadline, double fct, uint64_t bytes, double hops,
                                      uint16_t appid, double minbw, uint8_t objective, uint16_t sloid)
{
    m_flowStatsTrace(fid, deadline, fct, bytes, hops, appid, minbw, objective, sloid);
}

void
BulkSendApplication::DoInitialize()
{
    // Runs once for every application before the first one starts, so a
    // coflow's flows are all known to the shared bidder before any bid.
    if (m_flowid == 0)
    {
        static uint16_t nextId = 1;
        m_flowid = nextId++;
    }
    if (m_appid == 0)
    {
        m_appid = m_flowid;
    }
    if (m_flowtype == DMART_COFLOW && !m_coflow_bidder)
    {
        Ptr<TcpSocketState> defaults = CreateObject<TcpSocketState>();
        DoubleValue rate;
        defaults->GetAttribute("LinkRate", rate); // Mbps = bits per microsecond
        double slots = static_cast<double>(m_maxBytes) * 8.0 / std::max(1.0, rate.Get()) / 10.0;
        uint32_t fsn = static_cast<uint32_t>(std::max(1.0, slots));
        m_coflow_bidder = DmartCoflowBidder(m_appid);
        m_coflow_bidder->AddFlow(fsn, m_flowid, m_xsrc, m_xdst);
    }
    SourceApplication::DoInitialize();
}

void
BulkSendApplication::StartApplication() // Called at time specified by Start
{
    NS_LOG_FUNCTION(this);
    Address from;
    // Create the socket if not already
    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), m_tid);
        int ret = -1;

        // Fatal error if socket type is not NS3_SOCK_STREAM or NS3_SOCK_SEQPACKET
        if (m_socket->GetSocketType() != Socket::NS3_SOCK_STREAM &&
            m_socket->GetSocketType() != Socket::NS3_SOCK_SEQPACKET)
        {
            NS_FATAL_ERROR("Using BulkSend with an incompatible socket type. "
                           "BulkSend requires SOCK_STREAM or SOCK_SEQPACKET. "
                           "In other words, use TCP instead of UDP.");
        }

        NS_ABORT_MSG_IF(m_peer.IsInvalid(), "'Remote' attribute not properly set");

        if (!m_local.IsInvalid())
        {
            NS_ABORT_MSG_IF((Inet6SocketAddress::IsMatchingType(m_peer) &&
                             InetSocketAddress::IsMatchingType(m_local)) ||
                                (InetSocketAddress::IsMatchingType(m_peer) &&
                                 Inet6SocketAddress::IsMatchingType(m_local)),
                            "Incompatible peer and local address IP version");
            ret = m_socket->Bind(m_local);
        }
        else
        {
            if (Inet6SocketAddress::IsMatchingType(m_peer))
            {
                ret = m_socket->Bind6();
            }
            else if (InetSocketAddress::IsMatchingType(m_peer))
            {
                ret = m_socket->Bind();
            }
        }

        if (ret == -1)
        {
            NS_FATAL_ERROR("Failed to bind socket");
        }

        if (InetSocketAddress::IsMatchingType(m_peer))
        {
            m_socket->SetIpTos(m_tos); // Affects only IPv4 sockets.
        }

        Ptr<TcpSocketBase> tcpSocket = DynamicCast<TcpSocketBase>(m_socket);
        if (tcpSocket)
        {
	    // TODO Anos	
	    //tcpSocket->m_cflow_bidder = m_coflow_bidder;
 	    tcpSocket->SetUtility(m_valuation, m_metric);
	    if (m_flowBudget > 0)
	    {
	        // must precede SetFlowInit, which computes the initial bid
	        tcpSocket->SetAttribute("FlowBudget", DoubleValue(m_flowBudget));
	    }
 	    tcpSocket->SetFlowInit(m_maxBytes, m_deadline, m_numhops, m_flowid, m_flowtype, m_functype, m_appid, m_app_priority, Simulator::Now().GetSeconds(), m_xsrc, m_xdst, m_coflow_bidder, m_sloid);
	    tcpSocket->m_allow_register = m_allow_register;
	    tcpSocket->TraceConnectWithoutContext("FlowStats", MakeCallback(&BulkSendApplication::ForwardFlowStats, this));
            tcpSocket->TraceConnectWithoutContext(
                "Retransmission",
                MakeCallback(&BulkSendApplication::PacketRetransmitted, this));
        }
        m_socket->Connect(m_peer);
        m_socket->ShutdownRecv();
        m_socket->SetConnectCallback(MakeCallback(&BulkSendApplication::ConnectionSucceeded, this),
                                     MakeCallback(&BulkSendApplication::ConnectionFailed, this));
        m_socket->SetSendCallback(MakeCallback(&BulkSendApplication::DataSend, this));

    }
    if (m_connected)
    {
        m_socket->GetSockName(from);
        SendData(from, m_peer);
    }
}


void 
BulkSendApplication::StartNow() 
{ 
	this->StartApplication(); 
}

void
BulkSendApplication::StopApplication() // Called at time specified by Stop
{
    NS_LOG_FUNCTION(this);
    if (m_socket)
    {
        m_socket->Close();
        m_connected = false;
    }
    else
    {
        NS_LOG_WARN("BulkSendApplication found null socket to close in StopApplication");
    }
}

// Private helpers

void
BulkSendApplication::SendData(const Address& from, const Address& to)
{
    NS_LOG_FUNCTION(this);
    while (m_maxBytes == 0 || m_totBytes < m_maxBytes)
    { // Time to send more

        // uint64_t to allow the comparison later.
        // the result is in a uint32_t range anyway, because
        // m_sendSize is uint32_t.
        uint64_t toSend = m_sendSize;
        // Make sure we don't send too many
        if (m_maxBytes > 0)
        {
            toSend = std::min(toSend, m_maxBytes - m_totBytes);
        }

        NS_LOG_LOGIC("sending packet at " << Simulator::Now());
        Ptr<Packet> packet;
        if (m_unsentPacket)
        {
            packet = m_unsentPacket;
            toSend = packet->GetSize();
        }
        else if (m_enableSeqTsSizeHeader)
        {
            SeqTsSizeHeader header;
            header.SetSeq(m_seq++);
            header.SetSize(toSend);
            NS_ABORT_IF(toSend < header.GetSerializedSize());
            packet = Create<Packet>(toSend - header.GetSerializedSize());
            // Trace before adding header, for consistency with PacketSink
            m_txTraceWithSeqTsSize(packet, from, to, header);
            packet->AddHeader(header);
        }
        else
        {
            packet = Create<Packet>(toSend);
        }

        int actual = m_socket->Send(packet);
        if ((unsigned)actual == toSend)
        {
            m_totBytes += actual;
            m_txTrace(packet);
            m_unsentPacket = nullptr;
        }
        else if (actual == -1)
        {
            // We exit this loop when actual < toSend as the send side
            // buffer is full. The "DataSent" callback will pop when
            // some buffer space has freed up.
            NS_LOG_DEBUG("Unable to send packet; caching for later attempt");
            m_unsentPacket = packet;
            break;
        }
        else if (actual > 0 && (unsigned)actual < toSend)
        {
            // A Linux socket (non-blocking, such as in DCE) may return
            // a quantity less than the packet size.  Split the packet
            // into two, trace the sent packet, save the unsent packet
            NS_LOG_DEBUG("Packet size: " << packet->GetSize() << "; sent: " << actual
                                        << "; fragment saved: " << toSend - (unsigned)actual);
            Ptr<Packet> sent = packet->CreateFragment(0, actual);
            Ptr<Packet> unsent = packet->CreateFragment(actual, (toSend - (unsigned)actual));
            m_totBytes += actual;
            m_txTrace(sent);
            m_unsentPacket = unsent;
            break;
        }
        else
        {
            NS_FATAL_ERROR("Unexpected return value from m_socket->Send ()");
        }
    }
    // Check if time to close (all sent)
    if ((m_totBytes == m_maxBytes) && m_connected)
    {
	//double metric_obs = 0;
	Ptr<TcpSocketBase> tcpSocket = DynamicCast<TcpSocketBase>(m_socket);
	//if (tcpSocket) {
	//	if (m_flowtype == 2) {
	//	  if (m_deadline - tcpSocket->GetFlowFCT() > 0)
	//		metric_obs = 1;
	//	  else
	//		metric_obs = 0;
	//	}
	//	else if (m_flowtype == 1) {
	//		metric_obs = tcpSocket->GetFlowFCT();
	//	}

	//}
        m_socket->Close();
        m_connected = false;
    }
}

void
BulkSendApplication::ConnectionSucceeded(Ptr<Socket> socket)
{
    NS_LOG_FUNCTION(this << socket);
    NS_LOG_LOGIC("BulkSendApplication Connection succeeded");
    m_connected = true;
    Address from;
    Address to;
    socket->GetSockName(from);
    socket->GetPeerName(to);
    SendData(from, to);
}

void
BulkSendApplication::ConnectionFailed(Ptr<Socket> socket)
{
    NS_LOG_FUNCTION(this << socket);
    NS_LOG_LOGIC("BulkSendApplication, Connection Failed");
}

void
BulkSendApplication::DataSend(Ptr<Socket> socket, uint32_t)
{
    NS_LOG_FUNCTION(this);

    if (m_connected)
    { // Only send new data if the connection has completed
        Address from;
        Address to;
        socket->GetSockName(from);
        socket->GetPeerName(to);
        SendData(from, to);
    }
}

void
BulkSendApplication::PacketRetransmitted(Ptr<const Packet> p,
                                         const TcpHeader& header,
                                         const Address& localAddr,
                                         const Address& peerAddr,
                                         Ptr<const TcpSocketBase> socket)
{
    NS_LOG_FUNCTION(this << p << header << localAddr << peerAddr << socket);
    m_retransmissionTrace(p, header, localAddr, peerAddr, socket);
}

} // Namespace ns3
