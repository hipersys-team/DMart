/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-socket-factory.h"

#include "homa-l4-protocol.h"

#include "ns3/assert.h"
#include "ns3/socket.h"

namespace ns3
{

NS_OBJECT_ENSURE_REGISTERED(HomaSocketFactory);

TypeId
HomaSocketFactory::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaSocketFactory").SetParent<SocketFactory>().SetGroupName("Internet");
    return tid;
}

HomaSocketFactory::HomaSocketFactory()
    : m_homa(nullptr)
{
}

HomaSocketFactory::~HomaSocketFactory()
{
    NS_ASSERT(!m_homa);
}

void
HomaSocketFactory::SetHoma(Ptr<HomaL4Protocol> homa)
{
    m_homa = homa;
}

Ptr<Socket>
HomaSocketFactory::CreateSocket()
{
    return m_homa->CreateSocket();
}

void
HomaSocketFactory::DoDispose()
{
    m_homa = nullptr;
    Object::DoDispose();
}

} // namespace ns3
