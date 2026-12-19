/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-socket-factory.h"

#include "xpass-l4-protocol.h"

#include "ns3/assert.h"
#include "ns3/socket.h"

namespace ns3
{

NS_OBJECT_ENSURE_REGISTERED(XPassSocketFactory);

TypeId
XPassSocketFactory::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassSocketFactory").SetParent<SocketFactory>().SetGroupName("Internet");
    return tid;
}

XPassSocketFactory::XPassSocketFactory()
    : m_xpass(nullptr)
{
}

XPassSocketFactory::~XPassSocketFactory()
{
    NS_ASSERT(!m_xpass);
}

void
XPassSocketFactory::SetXPass(Ptr<XPassL4Protocol> xpass)
{
    m_xpass = xpass;
}

Ptr<Socket>
XPassSocketFactory::CreateSocket()
{
    return m_xpass->CreateSocket();
}

void
XPassSocketFactory::DoDispose()
{
    m_xpass = nullptr;
    Object::DoDispose();
}

} // namespace ns3
