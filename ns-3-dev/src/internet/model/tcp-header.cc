/*
 * Copyright (c) 2007 Georgia Tech Research Corporation
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Raj Bhattacharjea <raj.b@gatech.edu>
 */

#include "tcp-header.h"

#include "tcp-option.h"
#include "tcp-option-bid.h"

#include "ns3/address-utils.h"
#include "ns3/buffer.h"
#include "ns3/log.h"

#include <iostream>
#include <vector>
#include <stdint.h>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpHeader");

NS_OBJECT_ENSURE_REGISTERED(TcpHeader);


TcpHeader::TcpHeader()
    : Header(),
     m_sourcePort(0),
     m_destinationPort(0),
     m_sequenceNumber(0),
     m_ackNumber(0),
     m_length(5),
     m_flags(0),
     m_windowSize(0xffff),
     m_urgentPointer(0),
     //m_source(header.m_source),
     //m_destination(header.m_destination),
     m_protocol(6),
     m_calcChecksum(false),
     m_goodChecksum(true),
     //m_maxOptionsLen(header.m_maxOptionsLen),
     //m_options(header.m_options),
     m_optionsLen(0)
     //m_bid(0),
     //m_data_req(0),
     //m_flow_id(0),
     //m_auction_flags(0)

{
    NS_LOG_FUNCTION(this);
}


TcpHeader::TcpHeader(const TcpHeader& header)
     : Header(header),
     m_sourcePort(header.m_sourcePort),
     m_destinationPort(header.m_destinationPort),
     m_sequenceNumber(header.m_sequenceNumber),
     m_ackNumber(header.m_ackNumber),
     m_length(header.m_length),
     m_flags(header.m_flags),
     m_windowSize(header.m_windowSize),
     m_urgentPointer(header.m_urgentPointer),
     m_source(header.m_source),
     m_destination(header.m_destination),
     m_protocol(header.m_protocol),
     m_calcChecksum(header.m_calcChecksum),
     m_goodChecksum(header.m_goodChecksum),
     //m_maxOptionsLen(header.m_maxOptionsLen),
     m_options(header.m_options),
     m_optionsLen(header.m_optionsLen)
     //m_bid(header.m_bid),
     //m_data_req(header.m_data_req),
     //m_flow_id(header.m_flow_id),
     //m_auction_flags(header.m_auction_flags)
{
     NS_LOG_FUNCTION(this);
}

// Anos
// Copy everything except the options
TcpHeader::TcpHeader(const TcpHeader& header, uint32_t bid, uint16_t datareq, uint16_t fid, uint16_t aid, uint8_t aucflag, uint8_t curr_hop, uint8_t lose_hop)
     : Header(header),
     m_sourcePort(header.m_sourcePort),
     m_destinationPort(header.m_destinationPort),
     m_sequenceNumber(header.m_sequenceNumber),
     m_ackNumber(header.m_ackNumber),
     m_length(header.m_length),
     m_flags(header.m_flags),
     m_windowSize(header.m_windowSize),
     m_urgentPointer(header.m_urgentPointer),
     m_source(header.m_source),
     m_destination(header.m_destination),
     m_protocol(header.m_protocol),
     m_calcChecksum(header.m_calcChecksum),
     m_goodChecksum(header.m_goodChecksum),
     //m_maxOptionsLen(header.m_maxOptionsLen),
     //m_options(header.m_options),
     m_optionsLen(header.m_optionsLen)
     
     //m_bid(header.m_bid),
     //m_data_req(header.m_data_req),
     //m_flow_id(header.m_flow_id),
     //m_auction_flags(header.m_auction_flags)
{
    NS_LOG_FUNCTION(this);
    //std::cout<<"Copy constructor of BID \n"; 
    for (auto op = (header.m_options).begin(); op != (header.m_options).end(); ++op)
    {
	//std::cout<<"KIND : " << (*op)->GetKind()<<" \n";
	if ((*op)->GetKind() != TcpOption::BID) {
		m_options.push_back(*op);
	}
	else {
		Ptr<TcpOptionBid> option = CreateObject<TcpOptionBid>();
    		option->SetFlowId(fid);
    		option->SetAppId(aid);
    		option->SetBid(bid);
    		option->SetAuctionFlag(aucflag);
            option->SetCurrHop(curr_hop);
            option->SetLoseHop(lose_hop);
		option->SetDataReq(datareq);
		m_options.push_back(option);
	}
    }


}

std::string
TcpHeader::FlagsToString(uint8_t flags, const std::string& delimiter)
{
    static const char* flagNames[8] = {"FIN", "SYN", "RST", "PSH", "ACK", "URG", "ECE", "CWR"};
    std::string flagsDescription = "";
    for (uint8_t i = 0; i < 8; ++i)
    {
        if (flags & (1 << i))
        {
            if (!flagsDescription.empty())
            {
                flagsDescription += delimiter;
            }
            flagsDescription.append(flagNames[i]);
        }
    }
    return flagsDescription;
}

void
TcpHeader::EnableChecksums()
{
    m_calcChecksum = true;
}

void
TcpHeader::SetSourcePort(uint16_t port)
{
    m_sourcePort = port;
}

void
TcpHeader::SetDestinationPort(uint16_t port)
{
    m_destinationPort = port;
}

void
TcpHeader::SetSequenceNumber(SequenceNumber32 sequenceNumber)
{
    m_sequenceNumber = sequenceNumber;
}

void
TcpHeader::SetAckNumber(SequenceNumber32 ackNumber)
{
    m_ackNumber = ackNumber;
}

void
TcpHeader::SetFlags(uint8_t flags)
{
    m_flags = flags;
}

void
TcpHeader::SetWindowSize(uint16_t windowSize)
{
    m_windowSize = windowSize;
}

void
TcpHeader::SetUrgentPointer(uint16_t urgentPointer)
{
    m_urgentPointer = urgentPointer;
}

//// Anos Voldigoad
//void
//TcpHeader::SetBid(uint32_t bid)
//{
//    m_bid = bid;
//}
//
//void
//TcpHeader::SetDataReq(uint16_t data_req)
//{
//    m_data_req = data_req;
//}
//
//void
//TcpHeader::SetFlowId(uint8_t fid)
//{
//    m_flow_id = fid;
//    std::cout<<"FlowID set headache "<<fid<<"\n";
//}
//
//void
//TcpHeader::SetAuctionFlags(uint8_t aflags)
//{
//    m_auction_flags = aflags;
//}
//
//uint32_t
//TcpHeader::GetBid() const
//{
//    return m_bid; 
//}
//
//uint16_t 
//TcpHeader::GetDataReq() const
//{
//    return m_data_req; 
//}
//
//uint8_t 
//TcpHeader::GetFlowId() const
//{
//    return m_flow_id; 
//}
//
//uint8_t 
//TcpHeader::GetAuctionFlags() const
//{
//    return m_auction_flags; 
//}
//
//// Anos Voldigoad

uint16_t
TcpHeader::GetSourcePort() const
{
    return m_sourcePort;
}

uint16_t
TcpHeader::GetDestinationPort() const
{
    return m_destinationPort;
}

SequenceNumber32
TcpHeader::GetSequenceNumber() const
{
    return m_sequenceNumber;
}

SequenceNumber32
TcpHeader::GetAckNumber() const
{
    return m_ackNumber;
}

uint8_t
TcpHeader::GetLength() const
{
    return m_length;
}

uint8_t
TcpHeader::GetOptionLength() const
{
    return m_optionsLen;
}

uint8_t
TcpHeader::GetMaxOptionLength() const
{
    return m_maxOptionsLen;
}

uint8_t
TcpHeader::GetFlags() const
{
    return m_flags;
}

uint16_t
TcpHeader::GetWindowSize() const
{
    return m_windowSize;
}

uint16_t
TcpHeader::GetUrgentPointer() const
{
    return m_urgentPointer;
}

void
TcpHeader::InitializeChecksum(const Ipv4Address& source,
                              const Ipv4Address& destination,
                              uint8_t protocol)
{
    m_source = source;
    m_destination = destination;
    m_protocol = protocol;
}

void
TcpHeader::InitializeChecksum(const Ipv6Address& source,
                              const Ipv6Address& destination,
                              uint8_t protocol)
{
    m_source = source;
    m_destination = destination;
    m_protocol = protocol;
}

void
TcpHeader::InitializeChecksum(const Address& source, const Address& destination, uint8_t protocol)
{
    m_source = source;
    m_destination = destination;
    m_protocol = protocol;
}

uint16_t
TcpHeader::CalculateHeaderChecksum(uint16_t size) const
{
    /* Buffer size must be at least as large as the largest IP pseudo-header */
    /* [per RFC2460, but without consideration for IPv6 extension hdrs]      */
    /* Src address            16 bytes (more generally, Address::MAX_SIZE)   */
    /* Dst address            16 bytes (more generally, Address::MAX_SIZE)   */
    /* Upper layer pkt len    4 bytes                                        */
    /* Zero                   3 bytes                                        */
    /* Next header            1 byte                                         */

    uint32_t maxHdrSz = (2 * Address::MAX_SIZE) + 8;
    Buffer buf = Buffer(maxHdrSz);
    buf.AddAtStart(maxHdrSz);
    Buffer::Iterator it = buf.Begin();
    uint32_t hdrSize = 0;

    WriteTo(it, m_source);
    WriteTo(it, m_destination);
    if (Ipv4Address::IsMatchingType(m_source))
    {
        it.WriteU8(0);           /* protocol */
        it.WriteU8(m_protocol);  /* protocol */
        it.WriteU8(size >> 8);   /* length */
        it.WriteU8(size & 0xff); /* length */
        hdrSize = 12;
    }
    else
    {
        it.WriteU16(0);
        it.WriteU8(size >> 8);   /* length */
        it.WriteU8(size & 0xff); /* length */
        it.WriteU16(0);
        it.WriteU8(0);
        it.WriteU8(m_protocol); /* protocol */
        hdrSize = 40;
    }

    it = buf.Begin();
    /* we don't CompleteChecksum ( ~ ) now */
    return ~(it.CalculateIpChecksum(hdrSize));
}

bool
TcpHeader::IsChecksumOk() const
{
    return m_goodChecksum;
}

TypeId
TcpHeader::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpHeader")
                            .SetParent<Header>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpHeader>();
    return tid;
}

TypeId
TcpHeader::GetInstanceTypeId() const
{
    return GetTypeId();
}

void
TcpHeader::Print(std::ostream& os) const
{
    os << m_sourcePort << " > " << m_destinationPort;

    if (m_flags != 0)
    {
        os << " [" << FlagsToString(m_flags) << "]";
    }
    // Anos Voldigoad
    os << " Seq=" << m_sequenceNumber << " Ack=" << m_ackNumber << " Win=" << m_windowSize;
    
    for (auto op = m_options.begin(); op != m_options.end(); ++op)
    {
        os << " " << (*op)->GetInstanceTypeId().GetName() << "(";
        (*op)->Print(os);
        os << ")";
    }
}

uint32_t
TcpHeader::GetSerializedSize() const
{
    //std::cout<<"Serializedsize function of TCP header\n";
    return CalculateHeaderLength() * 4;
}

void
TcpHeader::Serialize(Buffer::Iterator start) const
{
    Buffer::Iterator i = start;
    i.WriteHtonU16(m_sourcePort);
    i.WriteHtonU16(m_destinationPort);
    i.WriteHtonU32(m_sequenceNumber.GetValue());
    i.WriteHtonU32(m_ackNumber.GetValue());
    i.WriteHtonU16(GetLength() << 12 | m_flags); // reserved bits are all zero
    i.WriteHtonU16(m_windowSize);
    i.WriteHtonU16(0);
    i.WriteHtonU16(m_urgentPointer);

    //// Anos Voldigoad
    //uint16_t solo_levelling_field = static_cast<uint16_t>(m_flow_id);
    //solo_levelling_field = static_cast<uint16_t>((solo_levelling_field << 8) + m_auction_flags);
    ////std::cout <<"Inside Serialize causing headache reading field : "<< solo_levelling_field <<" \n";
    //i.WriteHtonU32(m_bid);
    //i.WriteHtonU16(m_data_req);
    //i.WriteHtonU16(solo_levelling_field);
    //std::cout<<"TCP header serialized called successfully \n";
    // Anos Voldigoad

    // Serialize options if they exist
    // This implementation does not presently try to align options on word
    // boundaries using NOP options
    uint32_t optionLen = 0;

    for (auto op = m_options.begin(); op != m_options.end(); ++op)
    {
        optionLen += (*op)->GetSerializedSize();
        (*op)->Serialize(i);
        i.Next((*op)->GetSerializedSize());
    }
    

    // padding to word alignment; add ENDs and/or pad values (they are the same)
    while (optionLen % 4)
    {
        i.WriteU8(TcpOption::END);
        ++optionLen;
    }

    // Make checksum
    if (m_calcChecksum)
    {
        uint16_t headerChecksum = CalculateHeaderChecksum(start.GetSize());
        i = start;
        uint16_t checksum = i.CalculateIpChecksum(start.GetSize(), headerChecksum);

        i = start;
        i.Next(16);
        i.WriteU16(checksum);
    }
}

uint32_t
TcpHeader::Deserialize(Buffer::Iterator start)
{
    //std::cout<<"DEBUG: TCP deserialize it is \n";
    m_optionsLen = 0;
    Buffer::Iterator i = start;
    m_sourcePort = i.ReadNtohU16();
    m_destinationPort = i.ReadNtohU16();
    m_sequenceNumber = i.ReadNtohU32();
    m_ackNumber = i.ReadNtohU32();
    uint16_t field = i.ReadNtohU16();
    m_flags = field & 0xFF;
    m_length = field >> 12;
    m_windowSize = i.ReadNtohU16();
    i.Next(2);
    m_urgentPointer = i.ReadNtohU16();

    //// Anos Voldigoad
    //std::cout<<"DEBUG enetring Anos section of deserialize \n";
    //m_bid = i.ReadNtohU32();
    //m_data_req = i.ReadNtohU16();
    //uint16_t nfield = i.ReadNtohU16();
    //m_auction_flags = static_cast<uint8_t>(nfield & 0xFF);
    //m_flow_id = static_cast<uint8_t>(nfield >> 8);
    //std::cout <<"Inside Deserialize causing headache reading field : "<< nfield <<" flow id : " << m_flow_id << " Auction status : " << m_auction_flags <<" \n";
    //std::cout<<"DEBUG: TCP header de-serialized called successfully \n";
    // Anos Voldigoad

    // Deserialize options if they exist
    //std::cout<<"Starting with options : length total : " << static_cast<uint32_t>(m_length) << " \n";
    m_options.clear();
    uint32_t optionLen = (m_length - 5) * 4; // Anos Voldigoad changed 7 to 8
    if (optionLen > m_maxOptionsLen)
    {
        NS_LOG_ERROR("Illegal TCP option length " << optionLen << "; options discarded");
    	//std::cout<<"Illegal option length returning 20 \n";
        return 20;
    }
    while (optionLen)
    {
	//std::cout<<"Inside while loop of options \n";
        uint8_t kind = i.PeekU8();
	//std::cout<<"Kind : " <<static_cast<uint32_t>(kind) << "\n";
        Ptr<TcpOption> op;
        uint32_t optionSize;
        if (TcpOption::IsKindKnown(kind))
        {
            op = TcpOption::CreateOption(kind);
        }
        else
        {
            op = TcpOption::CreateOption(TcpOption::UNKNOWN);
            NS_LOG_WARN("Option kind " << static_cast<int>(kind) << " unknown, skipping.");
        }
        optionSize = op->Deserialize(i);
        if (optionSize != op->GetSerializedSize())
        {
            NS_LOG_ERROR("Option did not deserialize correctly");
            break;
        }
        if (optionLen >= optionSize)
        {
            optionLen -= optionSize;
            i.Next(optionSize);
            m_options.emplace_back(op);
            m_optionsLen += optionSize;
        }
        else
        {
            NS_LOG_ERROR("Option exceeds TCP option space; option discarded");
            break;
        }
        if (op->GetKind() == TcpOption::END)
        {
            while (optionLen)
            {
                // Discard padding bytes without adding to option list
                i.Next(1);
                --optionLen;
                ++m_optionsLen;
            }
        }
    }

    if (m_length != CalculateHeaderLength())
    {
	std::cout<<"Length mismatch in header \n";
        NS_LOG_ERROR("Mismatch between calculated length and in-header value");
    }

    // Do checksum
    if (m_calcChecksum)
    {
        uint16_t headerChecksum = CalculateHeaderChecksum(start.GetSize());
        i = start;
        uint16_t checksum = i.CalculateIpChecksum(start.GetSize(), headerChecksum);
        m_goodChecksum = (checksum == 0);
    }

    return GetSerializedSize();
}

uint8_t
TcpHeader::CalculateHeaderLength() const
{
    uint32_t len = 20; // Anos Voldigoad changed from 28 to 32

    for (auto i = m_options.begin(); i != m_options.end(); ++i)
    {
	//std::cout<<"Option kind : " << static_cast<uint32_t>((*i)->GetKind()) << " Length : " << static_cast<uint32_t>((*i)->GetSerializedSize()) <<" \n";
        len += (*i)->GetSerializedSize();
    }
    // Option list may not include padding; need to pad up to word boundary
    if (len % 4)
    {
        len += 4 - (len % 4);
    }
    return len >> 2;
}

bool
TcpHeader::AppendOption(Ptr<const TcpOption> option)
{
    if (m_optionsLen + option->GetSerializedSize() <= m_maxOptionsLen)
    {
        if (!TcpOption::IsKindKnown(option->GetKind()))
        {
            NS_LOG_WARN("The option kind " << static_cast<int>(option->GetKind()) << " is unknown");
            return false;
        }

        if (option->GetKind() != TcpOption::END)
        {
            m_options.push_back(option);
            m_optionsLen += option->GetSerializedSize();

            uint32_t totalLen = 20 + 3 + m_optionsLen;
            m_length = totalLen >> 2;
        }

        return true;
    }

    return false;
}

const TcpHeader::TcpOptionList&
TcpHeader::GetOptionList() const
{
    return m_options;
}

Ptr<const TcpOption>
TcpHeader::GetOption(uint8_t kind) const
{
    for (auto i = m_options.begin(); i != m_options.end(); ++i)
    {
        if ((*i)->GetKind() == kind)
        {
            return (*i);
        }
    }

    return nullptr;
}

bool
TcpHeader::HasOption(uint8_t kind) const
{
    for (auto i = m_options.begin(); i != m_options.end(); ++i)
    {
        if ((*i)->GetKind() == kind)
        {
            return true;
        }
    }

    return false;
}

bool
operator==(const TcpHeader& lhs, const TcpHeader& rhs)
{
    return (lhs.m_sourcePort == rhs.m_sourcePort &&
            lhs.m_destinationPort == rhs.m_destinationPort &&
            lhs.m_sequenceNumber == rhs.m_sequenceNumber && lhs.m_ackNumber == rhs.m_ackNumber &&
            lhs.m_flags == rhs.m_flags && lhs.m_windowSize == rhs.m_windowSize &&
            lhs.m_urgentPointer == rhs.m_urgentPointer);
}

std::ostream&
operator<<(std::ostream& os, const TcpHeader& tc)
{
    tc.Print(os);
    return os;
}

} // namespace ns3
