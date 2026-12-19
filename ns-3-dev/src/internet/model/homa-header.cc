/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-header.h"

#include "ns3/log.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("HomaHeader");

NS_OBJECT_ENSURE_REGISTERED(HomaHeader);

HomaHeader::HomaHeader()
    : m_srcPort(0),
      m_dstPort(0),
      m_txMsgId(0),
      m_flags(0),
      m_prio(0),
      m_msgSizeBytes(0),
      m_pktOffset(0),
      m_grantOffset(0),
      m_payloadSize(0)
{
}

HomaHeader::~HomaHeader()
{
}

TypeId
HomaHeader::GetTypeId()
{
    static TypeId tid = TypeId("ns3::HomaHeader")
                            .SetParent<Header>()
                            .SetGroupName("Internet")
                            .AddConstructor<HomaHeader>();
    return tid;
}

TypeId
HomaHeader::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
HomaHeader::Print(std::ostream& os) const
{
    os << m_srcPort << " > " << m_dstPort << " txMsgId: " << m_txMsgId
       << " prio: " << (uint16_t)m_prio << " msgSize: " << m_msgSizeBytes
       << " pktOffset: " << m_pktOffset << " grantOffset: " << m_grantOffset << " ["
       << FlagsToString(m_flags) << "]";
}

uint32_t
HomaHeader::GetSerializedSize() const
{
    return 18;
}

std::string
HomaHeader::FlagsToString(uint8_t flags)
{
    static const char* flagNames[5] = {"DATA", "GRANT", "RESEND", "ACK", "BUSY"};
    std::string description;
    for (uint8_t i = 0; i < 5; ++i)
    {
        if (flags & (1 << i))
        {
            if (!description.empty())
            {
                description += "|";
            }
            description.append(flagNames[i]);
        }
    }
    return description;
}

void
HomaHeader::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;

    i.WriteHtonU16(m_srcPort);
    i.WriteHtonU16(m_dstPort);
    i.WriteHtonU16(m_txMsgId);
    i.WriteU8(m_flags);
    i.WriteU8(m_prio);
    i.WriteHtonU32(m_msgSizeBytes);
    i.WriteHtonU16(m_pktOffset);
    i.WriteHtonU16(m_grantOffset);
    i.WriteHtonU16(m_payloadSize);
}

uint32_t
HomaHeader::Deserialize(Buffer::Iterator start)
{
    Buffer::Iterator i = start;

    m_srcPort = i.ReadNtohU16();
    m_dstPort = i.ReadNtohU16();
    m_txMsgId = i.ReadNtohU16();
    m_flags = i.ReadU8();
    m_prio = i.ReadU8();
    m_msgSizeBytes = i.ReadNtohU32();
    m_pktOffset = i.ReadNtohU16();
    m_grantOffset = i.ReadNtohU16();
    m_payloadSize = i.ReadNtohU16();

    return GetSerializedSize();
}

void
HomaHeader::SetSrcPort(uint16_t port)
{
    m_srcPort = port;
}

uint16_t
HomaHeader::GetSrcPort() const
{
    return m_srcPort;
}

void
HomaHeader::SetDstPort(uint16_t port)
{
    m_dstPort = port;
}

uint16_t
HomaHeader::GetDstPort() const
{
    return m_dstPort;
}

void
HomaHeader::SetTxMsgId(uint16_t txMsgId)
{
    m_txMsgId = txMsgId;
}

uint16_t
HomaHeader::GetTxMsgId() const
{
    return m_txMsgId;
}

void
HomaHeader::SetFlags(uint8_t flags)
{
    m_flags = flags;
}

uint8_t
HomaHeader::GetFlags() const
{
    return m_flags;
}

void
HomaHeader::SetPrio(uint8_t prio)
{
    m_prio = prio;
}

uint8_t
HomaHeader::GetPrio() const
{
    return m_prio;
}

void
HomaHeader::SetMsgSize(uint32_t msgSizeBytes)
{
    m_msgSizeBytes = msgSizeBytes;
}

uint32_t
HomaHeader::GetMsgSize() const
{
    return m_msgSizeBytes;
}

void
HomaHeader::SetPktOffset(uint16_t pktOffset)
{
    m_pktOffset = pktOffset;
}

uint16_t
HomaHeader::GetPktOffset() const
{
    return m_pktOffset;
}

void
HomaHeader::SetGrantOffset(uint16_t grantOffset)
{
    m_grantOffset = grantOffset;
}

uint16_t
HomaHeader::GetGrantOffset() const
{
    return m_grantOffset;
}

void
HomaHeader::SetPayloadSize(uint16_t payloadSize)
{
    m_payloadSize = payloadSize;
}

uint16_t
HomaHeader::GetPayloadSize() const
{
    return m_payloadSize;
}

HomaMinBwTag::HomaMinBwTag(double minBw)
    : m_minBw(minBw)
{
}

TypeId
HomaMinBwTag::GetTypeId()
{
    static TypeId tid = TypeId("ns3::HomaMinBwTag")
                             .SetParent<Tag>()
                             .SetGroupName("Internet")
                             .AddConstructor<HomaMinBwTag>();
    return tid;
}

TypeId
HomaMinBwTag::GetInstanceTypeId() const
{
    return GetTypeId();
}

uint32_t
HomaMinBwTag::GetSerializedSize() const
{
    return sizeof(double);
}

void
HomaMinBwTag::Serialize(TagBuffer i) const
{
    i.WriteDouble(m_minBw);
}

void
HomaMinBwTag::Deserialize(TagBuffer i)
{
    m_minBw = i.ReadDouble();
}

void
HomaMinBwTag::Print(std::ostream& os) const
{
    os << "minBw=" << m_minBw;
}

double
HomaMinBwTag::GetMinBw() const
{
    return m_minBw;
}

} // namespace ns3
