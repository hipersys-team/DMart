/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "tcp-option-bid.h"

#include "ns3/log.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpOptionBid");

NS_OBJECT_ENSURE_REGISTERED(TcpOptionBid);

TcpOptionBid::TcpOptionBid()
    : TcpOption(),
      m_bid(0),
      m_datareq(0),
      m_flowid(50),
      m_auctionflag(1),
      m_hop_data(0)
{
}

TcpOptionBid::~TcpOptionBid()
{
}

TypeId
TcpOptionBid::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpOptionBid")
                            .SetParent<TcpOption>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpOptionBid>();
    return tid;
}

TypeId
TcpOptionBid::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
TcpOptionBid::Print(std::ostream& os) const
{
    os << m_bid << ";" << m_datareq << ";" << m_flowid << ";" << m_appid << ";" << static_cast<uint32_t>(m_auctionflag) << ";" << static_cast<uint32_t>(m_hop_data);
}

uint32_t
TcpOptionBid::GetSerializedSize() const
{
    return 14;
}

void
TcpOptionBid::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;
    i.WriteU8(GetKind());       // Kind
    i.WriteU8(14);          	// Length
    i.WriteHtonU32(m_bid); 	// Bid
    i.WriteHtonU16(m_datareq);	// Datareq
    i.WriteHtonU16(m_flowid);	// Flowid 
    i.WriteHtonU16(m_appid);	// Appid 
    i.WriteU8(m_auctionflag);	// Auction flag	
    i.WriteU8(m_hop_data);	// Hop data
}

uint32_t
TcpOptionBid::Deserialize(Buffer::Iterator start)
{
    Buffer::Iterator i = start;

    uint8_t readKind = i.ReadU8();
    if (readKind != GetKind())
    {
        NS_LOG_WARN("Malformed Bid option");
        return 0;
    }

    uint8_t size = i.ReadU8();
    if (size != 14)
    {
        NS_LOG_WARN("Malformed Bid option");
        return 0;
    }
    m_bid = i.ReadNtohU32();
    m_datareq = i.ReadNtohU16();
    m_flowid = i.ReadNtohU16();
    m_appid = i.ReadNtohU16();
    m_auctionflag = i.ReadU8();
    m_hop_data = i.ReadU8();
    return GetSerializedSize();
}

uint8_t
TcpOptionBid::GetKind() const
{
    return TcpOption::BID;
}

uint32_t
TcpOptionBid::GetBid() const
{
    return m_bid;
}

uint16_t
TcpOptionBid::GetDataReq() const
{
    return m_datareq;
}

uint16_t
TcpOptionBid::GetFlowId() const
{
    return m_flowid;
}

uint16_t
TcpOptionBid::GetAppId() const
{
    return m_appid;
}

uint8_t
TcpOptionBid::GetAuctionFlag() const
{
    return m_auctionflag;
}


void
TcpOptionBid::SetBid(uint32_t bid)
{
    m_bid = bid;
}

void
TcpOptionBid::SetDataReq(uint16_t datareq)
{
    m_datareq = datareq;
}

void
TcpOptionBid::SetFlowId(uint16_t fid)
{
    m_flowid = fid;
}

void
TcpOptionBid::SetAppId(uint16_t aid)
{
    m_appid = aid;
}

void
TcpOptionBid::SetAuctionFlag(uint8_t flag)
{
    m_auctionflag = flag;
}

uint8_t
TcpOptionBid::GetGreyHop() const
{
    return (m_auctionflag & (0b11110000)) >> 4;
}

void
TcpOptionBid::SetGreyHop(uint8_t hop)
{
    m_auctionflag = ((hop & 0b00001111) << 4) | (m_auctionflag & 0b00001111);
}

uint8_t TcpOptionBid::GetCurrHop() const
{
    return m_hop_data & 0b00001111;
}

uint8_t TcpOptionBid::PeekNextCurrHop() const
{
    return (GetCurrHop() + 1) & 0b00001111;
}

uint8_t TcpOptionBid::IncrementCurrHop()
{
    // Only bump lower nibble so lose-hop (upper nibble) is not corrupted at curr==15.
    SetCurrHop((GetCurrHop() + 1) & 0b00001111);
    return GetCurrHop();
}

void TcpOptionBid::SetLoseHop(uint8_t hop)
{
    // Lose hop is the upper 4 bits
    m_hop_data = ((m_hop_data & 0b00001111) | ((hop & 0b00001111) << 4));
}

uint8_t TcpOptionBid::GetLoseHop() const
{
    return (m_hop_data & 0b11110000) >> 4;
}

void TcpOptionBid::SetCurrHop(uint8_t hop)
{
    m_hop_data = (m_hop_data & 0b11110000) | (hop & 0b00001111);
}

} // namespace ns3
