/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-send-application.h"

#include "ns3/address.h"
#include "ns3/log.h"
#include "ns3/ndp-socket-factory.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"
#include "ns3/uinteger.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NdpSendApplication");

NS_OBJECT_ENSURE_REGISTERED(NdpSendApplication);

TypeId
NdpSendApplication::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpSendApplication")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<NdpSendApplication>()
            .AddAttribute("Remote",
                          "The address of the destination (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&NdpSendApplication::m_peer),
                          MakeAddressChecker())
            .AddAttribute("MaxBytes",
                          "The size of the flow to send as a single NDP message.",
                          UintegerValue(1),
                          MakeUintegerAccessor(&NdpSendApplication::m_maxBytes),
                          MakeUintegerChecker<uint64_t>(1));
    return tid;
}

NdpSendApplication::NdpSendApplication()
    : m_socket(nullptr),
      m_maxBytes(1)
{
    NS_LOG_FUNCTION(this);
}

NdpSendApplication::~NdpSendApplication()
{
    NS_LOG_FUNCTION(this);
}

Ptr<Socket>
NdpSendApplication::GetSocket() const
{
    return m_socket;
}

void
NdpSendApplication::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), NdpSocketFactory::GetTypeId());
        m_socket->Bind();
    }

    Ptr<Packet> msg = Create<Packet>(static_cast<uint32_t>(m_maxBytes));
    int sentBytes = m_socket->SendTo(msg, 0, m_peer);
    if (sentBytes <= 0)
    {
        NS_LOG_ERROR("NdpSendApplication (flow " << m_flowid << ") failed to send its flow!");
    }
    else
    {
        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " NdpSendApplication (flow " << m_flowid << ") sent a flow of " << m_maxBytes
                    << " bytes.");
    }
}

void
NdpSendApplication::StopApplication()
{
    NS_LOG_FUNCTION(this);

    if (m_socket)
    {
        m_socket->Close();
    }
}

} // namespace ns3
