/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-send-application.h"

#include "ns3/address.h"
#include "ns3/log.h"
#include "ns3/packet.h"
#include "ns3/simulator.h"
#include "ns3/socket.h"
#include "ns3/uinteger.h"
#include "ns3/xpass-socket-factory.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("XPassSendApplication");

NS_OBJECT_ENSURE_REGISTERED(XPassSendApplication);

TypeId
XPassSendApplication::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassSendApplication")
            .SetParent<Application>()
            .SetGroupName("Applications")
            .AddConstructor<XPassSendApplication>()
            .AddAttribute("Remote",
                          "The address of the destination (InetSocketAddress)",
                          AddressValue(),
                          MakeAddressAccessor(&XPassSendApplication::m_peer),
                          MakeAddressChecker())
            .AddAttribute("MaxBytes",
                          "The size of the flow to send as a single ExpressPass message.",
                          UintegerValue(1),
                          MakeUintegerAccessor(&XPassSendApplication::m_maxBytes),
                          MakeUintegerChecker<uint64_t>(1));
    return tid;
}

XPassSendApplication::XPassSendApplication()
    : m_socket(nullptr),
      m_maxBytes(1)
{
    NS_LOG_FUNCTION(this);
}

XPassSendApplication::~XPassSendApplication()
{
    NS_LOG_FUNCTION(this);
}

Ptr<Socket>
XPassSendApplication::GetSocket() const
{
    return m_socket;
}

void
XPassSendApplication::StartApplication()
{
    NS_LOG_FUNCTION(this);

    if (!m_socket)
    {
        m_socket = Socket::CreateSocket(GetNode(), XPassSocketFactory::GetTypeId());
        m_socket->Bind();
    }

    Ptr<Packet> msg = Create<Packet>(static_cast<uint32_t>(m_maxBytes));
    int sentBytes = m_socket->SendTo(msg, 0, m_peer);
    if (sentBytes <= 0)
    {
        NS_LOG_ERROR("XPassSendApplication (flow " << m_flowid << ") failed to send its flow!");
    }
    else
    {
        NS_LOG_INFO(Simulator::Now().GetNanoSeconds()
                    << " XPassSendApplication (flow " << m_flowid << ") sent a flow of "
                    << m_maxBytes << " bytes.");
    }
}

void
XPassSendApplication::StopApplication()
{
    NS_LOG_FUNCTION(this);

    // The flow (if any) has already been handed to the ExpressPass layer;
    // nothing to tear down besides the socket.
    if (m_socket)
    {
        m_socket->Close();
    }
}

} // namespace ns3
