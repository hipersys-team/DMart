/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "cusprio-queue-disc.h"

#include "ns3/drop-tail-queue.h"
#include "ns3/log.h"
#include "ns3/tcp-option.h"
#include "ns3/tcp-option-bid.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("CusPrioQueueDisc");

NS_OBJECT_ENSURE_REGISTERED(CusPrioQueueDisc);

TypeId
CusPrioQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::CusPrioQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("TrafficControl")
            .AddConstructor<CusPrioQueueDisc>()
            .AddAttribute("MaxSize",
                          "The max queue size",
                          QueueSizeValue(QueueSize("100p")),
                          MakeQueueSizeAccessor(&QueueDisc::SetMaxSize, &QueueDisc::GetMaxSize),
                          MakeQueueSizeChecker())
            .AddAttribute("NumQueues",
                          "Number of priority levels/queues",
                          UintegerValue(8),
                          MakeUintegerAccessor(&CusPrioQueueDisc::m_num_queues),
                          MakeUintegerChecker<uint32_t>());
    return tid;
}

CusPrioQueueDisc::CusPrioQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::MULTIPLE_QUEUES)
{
    NS_LOG_FUNCTION(this);
}

CusPrioQueueDisc::~CusPrioQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

void
CusPrioQueueDisc::InitializeParams()
{

    NS_LOG_FUNCTION(this);
}


bool
CusPrioQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{

    NS_LOG_FUNCTION (this << item);
    uint32_t itemPriority = 1;
    uint16_t fid = 0;

    Ptr<Packet> packet = item->GetPacket();
    TcpHeader tcpHeader;
    uint8_t tcpflags_syn = tcpHeader.GetFlags() & TcpHeader::SYN;
    packet->PeekHeader(tcpHeader);
    if ((tcpHeader.HasOption(TcpOption::BID)) && ((tcpHeader.GetAckNumber()).GetValue() == 1))
    {
    	Ptr<const TcpOptionBid> tcp_bid;
    	tcp_bid = DynamicCast<const TcpOptionBid>(tcpHeader.GetOption(TcpOption::BID));
    	fid = tcp_bid->GetFlowId();
    	itemPriority = tcp_bid->GetBid();
    }
    if(tcpHeader.GetFlags() & TcpHeader::SYN)
    { // only a SYN or empty ACK packets. 
    	itemPriority = 1;
    }

    if (itemPriority < m_num_queues) 
    {
    	if (GetInternalQueue(itemPriority)->GetCurrentSize() + item > GetInternalQueue(itemPriority)->GetMaxSize())
    	{
    	    NS_LOG_LOGIC("Queue full -- dropping pkt");
    	    DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
    	    return false;
    	}
    	bool retval = GetInternalQueue(itemPriority)->Enqueue(item);
    	NS_LOG_LOGIC("Number packets " << GetInternalQueue(itemPriority)->GetNPackets());
    	NS_LOG_LOGIC("Number bytes " << GetInternalQueue(itemPriority)->GetNBytes());
        return retval;
    }
    else
    {
 	NS_LOG_LOGIC("Illegal Priority -- dropping pkt");
 	DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
	return false;

    }


}

Ptr<QueueDiscItem>
CusPrioQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);
    Ptr<QueueDiscItem> item;
    bool empty = true;
    for (uint32_t k = 0; k < m_num_queues; k++) {
    	if (GetInternalQueue(k)->GetNPackets() > 0) 
    	{
		item = GetInternalQueue(k)->Dequeue();
		empty = false;
		break;
    	}
    }
    
    if (empty)
    {	        
	NS_LOG_LOGIC("Queue empty");
       	return nullptr;
    }

    //std::cout<<"DEBUG : Packet size after deque : "<<packet->GetSize()<<" \n";
    //std::cout<<"Exiting Deque\n";
    return item;
}

Ptr<const QueueDiscItem>
CusPrioQueueDisc::DoPeek()
{
    NS_LOG_FUNCTION(this);

    Ptr<const QueueDiscItem> item = GetInternalQueue(0)->Peek();

    if (!item)
    {
        NS_LOG_LOGIC("Queue empty");
        return nullptr;
    }

    return item;
}

bool
CusPrioQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("CusPrioQueueDisc cannot have classes");
        return false;
    }

    if (GetNPacketFilters() > 0)
    {
        NS_LOG_ERROR("CusPrioQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        // add separate DropTail queue for Data and Ack packets
	// 0 : PROBE/SYN/ACK queue
	for (uint32_t k =0 ; k < m_num_queues; k++) {
        	AddInternalQueue(
            	CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(GetMaxSize())));
	}

    }

    if (GetNInternalQueues() < 1)
    {
        NS_LOG_ERROR("CusPrioQueueDisc needs 1 internal queue");
        return false;
    }

    return true;
}


} // namespace ns3
