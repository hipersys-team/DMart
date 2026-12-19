/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-packet-sink.h"

#include "ns3/address.h"
#include "ns3/log.h"
#include "ns3/ndp-header.h"
#include "ns3/ndp-socket-factory.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NdpPacketSink");

NS_OBJECT_ENSURE_REGISTERED(NdpPacketSink);

TypeId
NdpPacketSink::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpPacketSink")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<NdpPacketSink>()
            .AddAttribute("Local",
                          "The address on which to bind the receiving socket (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&NdpPacketSink::m_local),
                          MakeAddressChecker())
            .AddTraceSource("FlowStats",
                            "Statistics of the flow upon completion "
                            "(same signature as TcpSocketBase::FlowStats)",
                            MakeTraceSourceAccessor(&NdpPacketSink::m_flowStatsTrace),
                            "ns3::NdpPacketSink::FlowStatsTracedCallback");
    return tid;
}

NdpPacketSink::NdpPacketSink()
    : m_socket(nullptr)
{
    NS_LOG_FUNCTION(this);
}

NdpPacketSink::~NdpPacketSink()
{
    NS_LOG_FUNCTION(this);
}

void
NdpPacketSink::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), NdpSocketFactory::GetTypeId());
        if (m_socket->Bind(m_local) == -1)
        {
            NS_FATAL_ERROR("NdpPacketSink failed to bind to " << m_local);
        }
        m_socket->SetRecvCallback(MakeCallback(&NdpPacketSink::HandleRead, this));
    }
}

void
NdpPacketSink::StopApplication()
{
    NS_LOG_FUNCTION(this);

    if (m_socket)
    {
        m_socket->Close();
        m_socket->SetRecvCallback(MakeNullCallback<void, Ptr<Socket>>());
    }
}

void
NdpPacketSink::HandleRead(Ptr<Socket> socket)
{
    NS_LOG_FUNCTION(this << socket);

    Ptr<Packet> message;
    Address from;
    while ((message = socket->RecvFrom(from)))
    {
        // NDP delivers flows fully reassembled: one Recv == one flow done.
        // Add the one-way return latency (1 us/hop) so the FCT convention
        // matches the TCP baselines (sender-side completion). Unlike
        // XPass, NDP has no handshake to exclude here: the sender starts
        // moving real data immediately at m_flowStart (Sec 3.2: "senders
        // cannot probe before sending; they must send the first RTT at
        // line rate"), so no adjustment is needed.
        double fct = (Simulator::Now().GetSeconds() - m_flowStart) * 1000000.0
                     + static_cast<double>(m_numhops); // us

        double minBw = 1.0;
        NdpMinBwTag bwTag;
        if (message->PeekPacketTag(bwTag))
        {
            minBw = bwTag.GetMinBw();
        }

        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " NdpPacketSink (flow " << m_flowid << ") received a complete flow of "
                    << message->GetSize() << " bytes. FCT: " << fct << " us.");

        m_flowStatsTrace(m_flowid,
                         m_deadline,
                         fct,
                         message->GetSize(),
                         static_cast<double>(2 * m_numhops),
                         m_appid,
                         minBw,
                         m_functype,
                         m_sloid);
    }
}

} // namespace ns3
