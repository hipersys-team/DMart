/*
 * Copyright (c) 2025 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "pfabric-header.h"


#include "ns3/buffer.h"
#include "ns3/log.h"

#include <iostream>
#include <stdint.h>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("pFabricHeader");

NS_OBJECT_ENSURE_REGISTERED(pFabricHeader);


pFabricHeader::pFabricHeader()
    : Header(),
     m_priority(0)

{
    NS_LOG_FUNCTION(this);
}


pFabricHeader::pFabricHeader(const pFabricHeader& header)
     : Header(header),
     m_priority(header.m_priority)
{
     NS_LOG_FUNCTION(this);
}

void
pFabricHeader::SetPriority(uint32_t priority)
{
    m_priority = priority;
}



uint32_t
pFabricHeader::GetPriority() const
{
    return m_priority;
}


TypeId
pFabricHeader::GetTypeId()
{
    static TypeId tid = TypeId("ns3::pFabricHeader")
                            .SetParent<Header>()
                            .SetGroupName("Internet")
                            .AddConstructor<pFabricHeader>();
    return tid;
}

TypeId
pFabricHeader::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
pFabricHeader::Print(std::ostream& os) const
{
    os << "[PRIORITY HEADER : " << " > " << m_priority << "] \n";;
}

uint32_t
pFabricHeader::GetSerializedSize() const
{
    //std::cout<<"Serializedsize function of TCP header\n";
    return 4;
}

void
pFabricHeader::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;
    i.WriteHtonU32(m_priority);
}

uint32_t
pFabricHeader::Deserialize(Buffer::Iterator start)
{
    Buffer::Iterator i = start;
    m_priority = i.ReadNtohU32();

    return GetSerializedSize();
}


std::ostream&
operator<<(std::ostream& os, const pFabricHeader& tc)
{
    tc.Print(os);
    return os;
}

} // namespace ns3
