/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-header.h"

#include "ns3/log.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("XPassHeader");

NS_OBJECT_ENSURE_REGISTERED(XPassHeader);

XPassHeader::XPassHeader()
    : m_srcPort(0),
      m_dstPort(0),
      m_txMsgId(0),
      m_flags(0),
      m_seqNo(0),
      m_ackNo(0),
      m_creditSeq(0),
      m_creditSentTime(0),
      m_sendBufferRemaining(0),
      m_payloadSize(0)
{
}

XPassHeader::~XPassHeader()
{
}

TypeId
XPassHeader::GetTypeId()
{
    static TypeId tid = TypeId("ns3::XPassHeader")
                             .SetParent<Header>()
                             .SetGroupName("Internet")
                             .AddConstructor<XPassHeader>();
    return tid;
}

TypeId
XPassHeader::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
XPassHeader::Print(std::ostream& os) const
{
    os << m_srcPort << " > " << m_dstPort << " txMsgId: " << m_txMsgId << " seqNo: " << m_seqNo
       << " ackNo: " << m_ackNo << " creditSeq: " << m_creditSeq
       << " sendBufRemaining: " << m_sendBufferRemaining << " [" << FlagsToString(m_flags) << "]";
}

uint32_t
XPassHeader::GetSerializedSize() const
{
    return 33;
}

std::string
XPassHeader::FlagsToString(uint8_t flags)
{
    static const char* flagNames[5] = {"CREDIT_REQUEST", "CREDIT", "DATA", "CREDIT_STOP", "NACK"};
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
XPassHeader::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;

    i.WriteHtonU16(m_srcPort);
    i.WriteHtonU16(m_dstPort);
    i.WriteHtonU16(m_txMsgId);
    i.WriteU8(m_flags);
    i.WriteHtonU32(m_seqNo);
    i.WriteHtonU32(m_ackNo);
    i.WriteHtonU32(m_creditSeq);
    i.WriteHtonU64(m_creditSentTime);
    i.WriteHtonU32(m_sendBufferRemaining);
    i.WriteHtonU16(m_payloadSize);
}

uint32_t
XPassHeader::Deserialize(Buffer::Iterator start)
{
    Buffer::Iterator i = start;

    m_srcPort = i.ReadNtohU16();
    m_dstPort = i.ReadNtohU16();
    m_txMsgId = i.ReadNtohU16();
    m_flags = i.ReadU8();
    m_seqNo = i.ReadNtohU32();
    m_ackNo = i.ReadNtohU32();
    m_creditSeq = i.ReadNtohU32();
    m_creditSentTime = i.ReadNtohU64();
    m_sendBufferRemaining = i.ReadNtohU32();
    m_payloadSize = i.ReadNtohU16();

    return GetSerializedSize();
}

void
XPassHeader::SetSrcPort(uint16_t port)
{
    m_srcPort = port;
}

uint16_t
XPassHeader::GetSrcPort() const
{
    return m_srcPort;
}

void
XPassHeader::SetDstPort(uint16_t port)
{
    m_dstPort = port;
}

uint16_t
XPassHeader::GetDstPort() const
{
    return m_dstPort;
}

void
XPassHeader::SetTxMsgId(uint16_t txMsgId)
{
    m_txMsgId = txMsgId;
}

uint16_t
XPassHeader::GetTxMsgId() const
{
    return m_txMsgId;
}

void
XPassHeader::SetFlags(uint8_t flags)
{
    m_flags = flags;
}

uint8_t
XPassHeader::GetFlags() const
{
    return m_flags;
}

void
XPassHeader::SetSeqNo(uint32_t seqNo)
{
    m_seqNo = seqNo;
}

uint32_t
XPassHeader::GetSeqNo() const
{
    return m_seqNo;
}

void
XPassHeader::SetAckNo(uint32_t ackNo)
{
    m_ackNo = ackNo;
}

uint32_t
XPassHeader::GetAckNo() const
{
    return m_ackNo;
}

void
XPassHeader::SetCreditSeq(uint32_t creditSeq)
{
    m_creditSeq = creditSeq;
}

uint32_t
XPassHeader::GetCreditSeq() const
{
    return m_creditSeq;
}

void
XPassHeader::SetCreditSentTime(uint64_t ns)
{
    m_creditSentTime = ns;
}

uint64_t
XPassHeader::GetCreditSentTime() const
{
    return m_creditSentTime;
}

void
XPassHeader::SetSendBufferRemaining(uint32_t bytes)
{
    m_sendBufferRemaining = bytes;
}

uint32_t
XPassHeader::GetSendBufferRemaining() const
{
    return m_sendBufferRemaining;
}

void
XPassHeader::SetPayloadSize(uint16_t payloadSize)
{
    m_payloadSize = payloadSize;
}

uint16_t
XPassHeader::GetPayloadSize() const
{
    return m_payloadSize;
}

XPassDataStartTag::XPassDataStartTag(double dataStartSeconds)
    : m_dataStartSeconds(dataStartSeconds)
{
}

TypeId
XPassDataStartTag::GetTypeId()
{
    static TypeId tid = TypeId("ns3::XPassDataStartTag")
                            .SetParent<Tag>()
                            .SetGroupName("Internet")
                            .AddConstructor<XPassDataStartTag>();
    return tid;
}

TypeId
XPassDataStartTag::GetInstanceTypeId() const
{
    return GetTypeId();
}

uint32_t
XPassDataStartTag::GetSerializedSize() const
{
    return sizeof(double);
}

void
XPassDataStartTag::Serialize(TagBuffer i) const
{
    i.WriteDouble(m_dataStartSeconds);
}

void
XPassDataStartTag::Deserialize(TagBuffer i)
{
    m_dataStartSeconds = i.ReadDouble();
}

void
XPassDataStartTag::Print(std::ostream& os) const
{
    os << "dataStart=" << m_dataStartSeconds << "s";
}

double
XPassDataStartTag::GetDataStartSeconds() const
{
    return m_dataStartSeconds;
}

XPassMinBwTag::XPassMinBwTag(double minBw)
    : m_minBw(minBw)
{
}

TypeId
XPassMinBwTag::GetTypeId()
{
    static TypeId tid = TypeId("ns3::XPassMinBwTag")
                             .SetParent<Tag>()
                             .SetGroupName("Internet")
                             .AddConstructor<XPassMinBwTag>();
    return tid;
}

TypeId
XPassMinBwTag::GetInstanceTypeId() const
{
    return GetTypeId();
}

uint32_t
XPassMinBwTag::GetSerializedSize() const
{
    return sizeof(double);
}

void
XPassMinBwTag::Serialize(TagBuffer i) const
{
    i.WriteDouble(m_minBw);
}

void
XPassMinBwTag::Deserialize(TagBuffer i)
{
    m_minBw = i.ReadDouble();
}

void
XPassMinBwTag::Print(std::ostream& os) const
{
    os << "minBw=" << m_minBw;
}

double
XPassMinBwTag::GetMinBw() const
{
    return m_minBw;
}

} // namespace ns3
