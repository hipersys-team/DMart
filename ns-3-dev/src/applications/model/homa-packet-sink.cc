/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-packet-sink.h"

#include "ns3/address.h"
#include "ns3/homa-socket-factory.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("HomaPacketSink");

NS_OBJECT_ENSURE_REGISTERED(HomaPacketSink);

TypeId
HomaPacketSink::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaPacketSink")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<HomaPacketSink>()
            .AddAttribute("Local",
                          "The address on which to bind the receiving socket (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&HomaPacketSink::m_local),
                          MakeAddressChecker())
            .AddTraceSource("FlowStats",
                            "Statistics of the flow upon message completion "
                            "(same signature as TcpSocketBase::FlowStats)",
                            MakeTraceSourceAccessor(&HomaPacketSink::m_flowStatsTrace),
                            "ns3::HomaPacketSink::FlowStatsTracedCallback");
    return tid;
}

HomaPacketSink::HomaPacketSink()
    : m_socket(nullptr)
{
    NS_LOG_FUNCTION(this);
}

HomaPacketSink::~HomaPacketSink()
{
    NS_LOG_FUNCTION(this);
}

void
HomaPacketSink::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), HomaSocketFactory::GetTypeId());
        if (m_socket->Bind(m_local) == -1)
        {
            NS_FATAL_ERROR("HomaPacketSink failed to bind to " << m_local);
        }
        m_socket->SetRecvCallback(MakeCallback(&HomaPacketSink::HandleRead, this));
    }
}

void
HomaPacketSink::StopApplication()
{
    NS_LOG_FUNCTION(this);

    if (m_socket)
    {
        m_socket->Close();
        m_socket->SetRecvCallback(MakeNullCallback<void, Ptr<Socket>>());
    }
}

void
HomaPacketSink::HandleRead(Ptr<Socket> socket)
{
    NS_LOG_FUNCTION(this << socket);

    Ptr<Packet> message;
    Address from;
    while ((message = socket->RecvFrom(from)))
    {
        // Homa delivers messages fully reassembled: one Recv == one flow done.
        // This is the RECEIVER-side (one-way) completion time. The accounted
        // FCT is stamped at the sender when the final ACK arrives (see
        // HomaSendApplication's FlowStats), matching the TCP baselines.
        double fct = (Simulator::Now().GetSeconds() - m_flowStart) * 1000000.0; // us

        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " HomaPacketSink (flow " << m_flowid << ") received a complete message of "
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
