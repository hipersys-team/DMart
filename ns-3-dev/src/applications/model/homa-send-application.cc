/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-send-application.h"

#include "ns3/address.h"
#include "ns3/homa-l4-protocol.h"
#include "ns3/homa-socket-factory.h"
#include "ns3/inet-socket-address.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"
#include "ns3/uinteger.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("HomaSendApplication");

NS_OBJECT_ENSURE_REGISTERED(HomaSendApplication);

TypeId
HomaSendApplication::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaSendApplication")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<HomaSendApplication>()
            .AddAttribute("Remote",
                          "The address of the destination (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&HomaSendApplication::m_peer),
                          MakeAddressChecker())
            .AddAttribute("MaxBytes",
                          "The size of the message to send as a single Homa message.",
                          UintegerValue(1),
                          MakeUintegerAccessor(&HomaSendApplication::m_maxBytes),
                          MakeUintegerChecker<uint64_t>(1))
            .AddTraceSource("FlowStats",
                            "Statistics of the flow when the final ACK arrives back at "
                            "the sender (same signature as TcpSocketBase::FlowStats)",
                            MakeTraceSourceAccessor(&HomaSendApplication::m_flowStatsTrace),
                            "ns3::HomaSendApplication::FlowStatsTracedCallback");
    return tid;
}

HomaSendApplication::HomaSendApplication()
    : m_socket(nullptr),
      m_maxBytes(1)
{
    NS_LOG_FUNCTION(this);
}

HomaSendApplication::~HomaSendApplication()
{
    NS_LOG_FUNCTION(this);
}

Ptr<Socket>
HomaSendApplication::GetSocket() const
{
    return m_socket;
}

void
HomaSendApplication::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), HomaSocketFactory::GetTypeId());
        m_socket->Bind();

        // FCT is stamped at the sender when the final ACK arrives (full
        // round trip, same convention as the TCP baselines). Every app on
        // the node hears this trace and filters by its own destination.
        Ptr<HomaL4Protocol> homa = GetNode()->GetObject<HomaL4Protocol>();
        if (homa)
        {
            homa->TraceConnectWithoutContext(
                "MsgAcked",
                MakeCallback(&HomaSendApplication::HandleMsgAcked, this));
        }
    }

    m_sendStart = Simulator::Now();
    Ptr<Packet> msg = Create<Packet>(static_cast<uint32_t>(m_maxBytes));
    int sentBytes = m_socket->SendTo(msg, 0, m_peer);
    if (sentBytes <= 0)
    {
        NS_LOG_ERROR("HomaSendApplication (flow " << m_flowid << ") failed to send its message!");
    }
    else
    {
        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " HomaSendApplication (flow " << m_flowid << ") sent a message of "
                    << m_maxBytes << " bytes.");
    }
}

void
HomaSendApplication::HandleMsgAcked(uint64_t msgSizeBytes,
                                    Ipv4Address saddr,
                                    Ipv4Address daddr,
                                    uint16_t sport,
                                    uint16_t dport,
                                    double minBw)
{
    NS_LOG_FUNCTION(this << msgSizeBytes << saddr << daddr << sport << dport << minBw);

    if (m_reported)
    {
        return;
    }
    // Destination ports are unique per flow in the market-simulator scratch
    // files, so (daddr, dport) identifies this application's message.
    InetSocketAddress peer = InetSocketAddress::ConvertFrom(m_peer);
    if (peer.GetPort() != dport || peer.GetIpv4() != daddr)
    {
        return;
    }
    m_reported = true;

    double fct = (Simulator::Now() - m_sendStart).GetSeconds() * 1000000.0; // us
    NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                << " HomaSendApplication (flow " << m_flowid
                << ") message fully ACKed. FCT: " << fct << " us.");

    m_flowStatsTrace(m_flowid,
                     m_deadline,
                     fct,
                     msgSizeBytes,
                     static_cast<double>(2 * m_numhops),
                     m_appid,
                     minBw,
                     m_functype,
                     m_sloid);
}

void
HomaSendApplication::StopApplication()
{
    NS_LOG_FUNCTION(this);

    // The message (if any) has already been handed to the Homa layer;
    // nothing to tear down besides the socket.
    if (m_socket)
    {
        m_socket->Close();
    }
}

} // namespace ns3
