/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-packet-sink.h"

#include "ns3/address.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"
#include "ns3/xpass-header.h"
#include "ns3/xpass-socket-factory.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("XPassPacketSink");

NS_OBJECT_ENSURE_REGISTERED(XPassPacketSink);

TypeId
XPassPacketSink::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassPacketSink")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<XPassPacketSink>()
            .AddAttribute("Local",
                          "The address on which to bind the receiving socket (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&XPassPacketSink::m_local),
                          MakeAddressChecker())
            .AddTraceSource("FlowStats",
                            "Statistics of the flow upon completion "
                            "(same signature as TcpSocketBase::FlowStats)",
                            MakeTraceSourceAccessor(&XPassPacketSink::m_flowStatsTrace),
                            "ns3::XPassPacketSink::FlowStatsTracedCallback");
    return tid;
}

XPassPacketSink::XPassPacketSink()
    : m_socket(nullptr)
{
    NS_LOG_FUNCTION(this);
}

XPassPacketSink::~XPassPacketSink()
{
    NS_LOG_FUNCTION(this);
}

void
XPassPacketSink::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), XPassSocketFactory::GetTypeId());
        if (m_socket->Bind(m_local) == -1)
        {
            NS_FATAL_ERROR("XPassPacketSink failed to bind to " << m_local);
        }
        m_socket->SetRecvCallback(MakeCallback(&XPassPacketSink::HandleRead, this));
    }
}

void
XPassPacketSink::StopApplication()
{
    NS_LOG_FUNCTION(this);

    if (m_socket)
    {
        m_socket->Close();
        m_socket->SetRecvCallback(MakeNullCallback<void, Ptr<Socket>>());
    }
}

void
XPassPacketSink::HandleRead(Ptr<Socket> socket)
{
    NS_LOG_FUNCTION(this << socket);

    Ptr<Packet> message;
    Address from;
    while ((message = socket->RecvFrom(from)))
    {
        // ExpressPass delivers flows fully reassembled: one Recv == one flow done.
        //
        // The FCT clock starts when the sender was actually cleared to move
        // data (its CREDIT_REQUEST_SENT->CREDIT_RECEIVING transition,
        // echoed here via XPassDataStartTag), not at the flow's nominal
        // schedule time m_flowStart. This is the same convention
        // TcpSocketBase uses for the TCP 3-way handshake: m_startTime is
        // stamped at SYN_SENT->ESTABLISHED, not at SYN (see that transition
        // in tcp-socket-base.cc). Without this, XPass is charged a full
        // extra RTT of connection setup that DCTCP/Homa are not, which is
        // not a fair comparison of steady-state transfer. Falls back to
        // m_flowStart if the tag is somehow missing (e.g. a flow that never
        // got a single CREDIT before the simulation ended).
        double effectiveStart = m_flowStart;
        XPassDataStartTag startTag;
        if (message->PeekPacketTag(startTag))
        {
            effectiveStart = startTag.GetDataStartSeconds();
        }

        // Add the one-way return latency (1 us/hop) so the FCT convention
        // matches the TCP baselines (sender-side completion).
        double fct = (Simulator::Now().GetSeconds() - effectiveStart) * 1000000.0
                     + static_cast<double>(m_numhops); // us

        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " XPassPacketSink (flow " << m_flowid << ") received a complete flow of "
                    << message->GetSize() << " bytes. FCT: " << fct << " us.");

        m_flowStatsTrace(m_flowid,
                         m_deadline,
                         fct,
                         message->GetSize(),
                         static_cast<double>(2 * m_numhops),
                         m_appid,
                         0.0,
                         m_functype,
                         m_sloid);
    }
}

} // namespace ns3
