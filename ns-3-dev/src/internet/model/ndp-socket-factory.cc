/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-socket-factory.h"

#include "ndp-l4-protocol.h"

#include "ns3/assert.h"
#include "ns3/socket.h"

namespace ns3
{

NS_OBJECT_ENSURE_REGISTERED(NdpSocketFactory);

TypeId
NdpSocketFactory::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpSocketFactory").SetParent<SocketFactory>().SetGroupName("Internet");
    return tid;
}

NdpSocketFactory::NdpSocketFactory()
    : m_ndp(nullptr)
{
}

NdpSocketFactory::~NdpSocketFactory()
{
    NS_ASSERT(!m_ndp);
}

void
NdpSocketFactory::SetNdp(Ptr<NdpL4Protocol> ndp)
{
    m_ndp = ndp;
}

Ptr<Socket>
NdpSocketFactory::CreateSocket()
{
    return m_ndp->CreateSocket();
}

void
NdpSocketFactory::DoDispose()
{
    m_ndp = nullptr;
    Object::DoDispose();
}

} // namespace ns3
