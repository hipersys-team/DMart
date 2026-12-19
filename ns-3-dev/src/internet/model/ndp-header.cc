/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-header.h"

#include "ns3/log.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NdpHeader");

NS_OBJECT_ENSURE_REGISTERED(NdpHeader);

NdpHeader::NdpHeader()
    : m_srcPort(0),
      m_dstPort(0),
      m_flowId(0),
      m_flags(0),
      m_seqNo(0),
      m_totalBytes(0),
      m_pullCounter(0),
      m_payloadSize(0)
{
}

NdpHeader::~NdpHeader()
{
}

TypeId
NdpHeader::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpHeader").SetParent<Header>().SetGroupName("Internet").AddConstructor<NdpHeader>();
    return tid;
}

TypeId
NdpHeader::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
NdpHeader::Print(std::ostream& os) const
{
    os << m_srcPort << " > " << m_dstPort << " flowId: " << m_flowId << " seqNo: " << m_seqNo
       << " totalBytes: " << m_totalBytes << " pullCounter: " << m_pullCounter << " ["
       << FlagsToString(m_flags) << "]";
}

uint32_t
NdpHeader::GetSerializedSize() const
{
    return 21;
}

std::string
NdpHeader::FlagsToString(uint8_t flags)
{
    static const char* flagNames[6] = {"DATA", "ACK", "NACK", "PULL", "TRIMMED", "RETURNED"};
    std::string description;
    for (uint8_t i = 0; i < 6; ++i)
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
NdpHeader::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;

    i.WriteHtonU16(m_srcPort);
    i.WriteHtonU16(m_dstPort);
    i.WriteHtonU16(m_flowId);
    i.WriteU8(m_flags);
    i.WriteHtonU32(m_seqNo);
    i.WriteHtonU32(m_totalBytes);
    i.WriteHtonU32(m_pullCounter);
    i.WriteHtonU16(m_payloadSize);
}

uint32_t
NdpHeader::Deserialize(Buffer::Iterator start)
{
    Buffer::Iterator i = start;

    m_srcPort = i.ReadNtohU16();
    m_dstPort = i.ReadNtohU16();
    m_flowId = i.ReadNtohU16();
    m_flags = i.ReadU8();
    m_seqNo = i.ReadNtohU32();
    m_totalBytes = i.ReadNtohU32();
    m_pullCounter = i.ReadNtohU32();
    m_payloadSize = i.ReadNtohU16();

    return GetSerializedSize();
}

void
NdpHeader::SetSrcPort(uint16_t port)
{
    m_srcPort = port;
}

uint16_t
NdpHeader::GetSrcPort() const
{
    return m_srcPort;
}

void
NdpHeader::SetDstPort(uint16_t port)
{
    m_dstPort = port;
}

uint16_t
NdpHeader::GetDstPort() const
{
    return m_dstPort;
}

void
NdpHeader::SetFlowId(uint16_t flowId)
{
    m_flowId = flowId;
}

uint16_t
NdpHeader::GetFlowId() const
{
    return m_flowId;
}

void
NdpHeader::SetFlags(uint8_t flags)
{
    m_flags = flags;
}

uint8_t
NdpHeader::GetFlags() const
{
    return m_flags;
}

void
NdpHeader::SetSeqNo(uint32_t seqNo)
{
    m_seqNo = seqNo;
}

uint32_t
NdpHeader::GetSeqNo() const
{
    return m_seqNo;
}

void
NdpHeader::SetTotalBytes(uint32_t bytes)
{
    m_totalBytes = bytes;
}

uint32_t
NdpHeader::GetTotalBytes() const
{
    return m_totalBytes;
}

void
NdpHeader::SetPullCounter(uint32_t count)
{
    m_pullCounter = count;
}

uint32_t
NdpHeader::GetPullCounter() const
{
    return m_pullCounter;
}

void
NdpHeader::SetPayloadSize(uint16_t size)
{
    m_payloadSize = size;
}

uint16_t
NdpHeader::GetPayloadSize() const
{
    return m_payloadSize;
}

NdpMinBwTag::NdpMinBwTag(double minBw)
    : m_minBw(minBw)
{
}

TypeId
NdpMinBwTag::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpMinBwTag").SetParent<Tag>().SetGroupName("Internet").AddConstructor<NdpMinBwTag>();
    return tid;
}

TypeId
NdpMinBwTag::GetInstanceTypeId() const
{
    return GetTypeId();
}

uint32_t
NdpMinBwTag::GetSerializedSize() const
{
    return sizeof(double);
}

void
NdpMinBwTag::Serialize(TagBuffer i) const
{
    i.WriteDouble(m_minBw);
}

void
NdpMinBwTag::Deserialize(TagBuffer i)
{
    m_minBw = i.ReadDouble();
}

void
NdpMinBwTag::Print(std::ostream& os) const
{
    os << "minBw=" << m_minBw;
}

double
NdpMinBwTag::GetMinBw() const
{
    return m_minBw;
}

} // namespace ns3
