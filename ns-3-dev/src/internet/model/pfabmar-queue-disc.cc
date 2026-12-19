/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Stefano Avallone <stavallo@unina.it>
 */


#include "ns3/log.h"
#include "ns3/tcp-option-bid.h"
#include "ns3/tcp-option.h"
#include "ns3/core-module.h"
#include "pfabric-queue-disc.h"
#include "ns3/object-factory.h"
#include "ns3/drop-tail-queue.h"
#include "ns3/ipv4-header.h"
#include <set>
#include "ns3/tcp-header.h"

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("PfabmarQueueDisc");

NS_OBJECT_ENSURE_REGISTERED (PfabmarQueueDisc);

TypeId PfabmarQueueDisc::GetTypeId()
{
	static TypeId tid = TypeId ("ns3::PfabmarQueueDisc")
		.SetParent<QueueDisc> ()
		.SetGroupName ("pFabricMarket")
		.AddConstructor<PfabmarQueueDisc> ()
		.AddAttribute ("MaxSize",
				"The max queue size",
				QueueSizeValue(QueueSize("100p")),
				MakeQueueSizeAccessor(&PfabmarQueueDisc::SetMaxSize, &PfabmarQueueDisc::GetMaxSize),
				MakeQueueSizeChecker ());
	return tid;
}

bool
PfabmarQueueDisc::SetMaxSize(QueueSize size)
{
	QueueDisc::SetMaxSize(size);
	return m_internalQueue->SetMaxSize(size);
}

QueueSize
PfabmarQueueDisc::GetMaxSize() const {
	return QueueDisc::GetMaxSize();
}

PfabmarQueueDisc::PfabmarQueueDisc()
	 : QueueDisc(QueueDiscSizePolicy::SINGLE_INTERNAL_QUEUE) 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = CreateObject<pFabricInternalQueue> ();
}


PfabmarQueueDisc::~PfabmarQueueDisc() 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = nullptr;
}

bool
PfabmarQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
	NS_LOG_FUNCTION (this << item);

	Ptr<QueueDiscItem> enqItem = m_internalQueue->DoEnqueue(item);

	if (enqItem) // if it's not null, it means same/another item has been dropped instead. 
	{
		NS_LOG_LOGIC ("Queue full -- dropping pkt");
		DropBeforeEnqueue (item, LIMIT_EXCEEDED_DROP); // to avoid assert failures
		//m_traceDrop(enqItem);
		return false;
	}

	GetInternalQueue (0)->Enqueue (item); GetInternalQueue (0)->Dequeue (); // TODO : what is this : <to avoid assert failure>

	return true;
}

Ptr<QueueDiscItem> 
PfabmarQueueDisc::DoDequeue()
{
	NS_LOG_FUNCTION (this);

	Ptr<QueueDiscItem> item = m_internalQueue->DoDequeue();

	if (!item)
	{
		NS_LOG_LOGIC ("Queue empty");
		return nullptr;
	}

	return item;
}

Ptr<const QueueDiscItem>
PfabmarQueueDisc::DoPeek()
{
	NS_LOG_FUNCTION (this);
	Ptr<const QueueDiscItem> item = GetInternalQueue(0)->Peek();
	std::cout<<"Do PEEK called \n";
	if (!item)
	{
		NS_LOG_LOGIC ("Queue empty");
		return nullptr;
	}

	return item;
}

bool
PfabmarQueueDisc::CheckConfig()
{
	NS_LOG_FUNCTION (this);
	if (GetNQueueDiscClasses () > 0)
	{
		NS_LOG_ERROR ("PfabmarQueueDisc cannot have classes");
		return false;
	}

	if (GetNPacketFilters () > 0)
	{
		NS_LOG_ERROR ("PfabmarQueueDisc needs no packet filter");
		return false;
	}

	if (GetNInternalQueues () == 0)
	{
		// add a DropTail queue
		AddInternalQueue(	
            	CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(GetMaxSize())));
	}

	if (GetNInternalQueues () != 1)
	{
		NS_LOG_ERROR ("PfabmarQueueDisc needs 1 internal queue");
		return false;
	}

	return true;
}

void
PfabmarQueueDisc::InitializeParams()
{
	NS_LOG_FUNCTION (this);
}





/************************************/
/***** pFabric Internal Queue ******/
/************************************/

TypeId pFabricInternalQueue::GetTypeId (void) {
	static TypeId tid = TypeId ("ns3::pFabricInternalQueue")
		.SetParent<QueueDisc> ()
		.SetGroupName ("pFabric")
		.AddConstructor<pFabricInternalQueue>();

	return tid;
}

PfabmarInternalQueue::PfabmarInternalQueue()
{
	NS_LOG_FUNCTION (this);
	m_maxSize = QueueSize (QueueSizeUnit::PACKETS, 1000);
	m_nPackets = 0;
	m_nBytes = 0;
}

PfabmarInternalQueue::~pFabricInternalQueue()
{
	NS_LOG_FUNCTION (this);
}


Ptr<QueueDiscItem>
PfabmarInternalQueue::DoEnqueue(Ptr<QueueDiscItem> item)
{
	NS_LOG_FUNCTION (this << item);
        std::cout<<"Entering pfabric enque \n ";
	uint32_t itemPriority = 1;
	uint16_t fid = 0;
	uint32_t payment = 0;
	Ptr<Packet> packet = item->GetPacket();
      	std::cout << packet->ToString() << std::endl;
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
		std::cout<<"Flow : " << fid << " sent a SYN so prority : " << itemPriority << " \n";
	}
	//else 

	std::cout<<"Inside Pfabric Enque priority : "<<itemPriority<<" \n";
      	std::cout<<"This is how the TCP header looks like on ENQUE ::::::::::::::::::: \n";
      	std::cout << packet->ToString() << std::endl;
	std::cout<<"Done printing ::::::::::::::::::: \n";
	pFabricQueueItem pItem = pFabricQueueItem(item, fid, itemPriority);

	Ptr<QueueDiscItem> toBeDroppedItem = nullptr;
	bool dropFlag = false;
	std::cout<<"Current queue size : " << GetCurrentSize () <<" Max size : " << GetMaxSize () <<" \n";
	std::cout<<"MnPackets : "<<m_nPackets<<" \n";
	bool found = false;
	uint32_t index = 0;
	uint32_t maxelement = 0;
	if (GetCurrentSize () + item > GetMaxSize ()) {
		dropFlag = true;
		NS_LOG_LOGIC ("Queue full -- dropping pkt");
		std::cout<<"Pfabric queue full, dropping packet \n";
		for(uint32_t i = 0; i < m_queue.size() ; i++){
			std::cout<<"SHIT : "<< i<< " , " << "Flow : " << m_queue[i].m_flowId << " " << m_queue[i].m_priority<<" \n";
			if((m_queue[i].m_priority > maxelement)) {
				index = i;
				maxelement = m_queue[i].m_priority;
				//found = true;
				//break;
			}
		}
		if ((maxelement > itemPriority) && (m_queue[index].m_flowId != fid))
		{
			std::cout<<"Dropping Flow : "<<m_queue[index].m_flowId << " Priority : " << maxelement <<" \n";
			toBeDroppedItem = m_queue[index].m_item;
			Ptr<Packet> packet1 = toBeDroppedItem->GetPacket();
			m_queue.erase(m_queue.begin() + index);
		}
		else { // well, all other entities in the queue are of more priority.
			return item;
		}
		//TcpHeader newheader;
		//packet1->PeekHeader(newheader);
		//std::cout<<"FOUND something to drop : " <<newheader.GetBid()<<" \n";
	}
	else {
		m_nPackets++;
		std::cout<<"Inside else MnPackets : "<<m_nPackets<<" \n";
		m_nBytes += item->GetSize();
	}

	m_queue.push_back(pItem);
	// TODO : Sort the queue in decreasing order of priority - Sanjoli
	std::stable_sort(m_queue.begin(), m_queue.end(),  [](const pFabricQueueItem& a, const pFabricQueueItem& b) {
                  return (a.m_priority < b.m_priority) && (a.m_flowId != b.m_flowId); // 'a' comes before 'b' if a.priority is smaller
              });
	std::cout<<"After sorting inside pfabric queue : \n";
	for(uint32_t i = 0; i < m_queue.size() ; i++){
		std::cout<<"SHIT : "<< i<< " , " << "Flow : " << m_queue[i].m_flowId <<" Priority : "<< m_queue[i].m_priority<<" \n";

	}

	if(dropFlag){
		Ptr<Packet> packet1 = toBeDroppedItem->GetPacket();
		TcpHeader newheader;
		packet1->PeekHeader(newheader);
    		if (newheader.HasOption(TcpOption::BID))
    		{
        		Ptr<const TcpOptionBid> new_bid;
        		new_bid = DynamicCast<const TcpOptionBid>(newheader.GetOption(TcpOption::BID));
			std::cout<<"Premption occurred for enque : "<<new_bid->GetBid()<<" \n";
		}
		return toBeDroppedItem;
	}
	return NULL; // successfully enqueuing the item. No packet has been dropped. 
}


Ptr<QueueDiscItem>
PfabmarInternalQueue::DoDequeue()
{
	if(m_nPackets.Get() == 0)
		return nullptr;

	Ptr<QueueDiscItem> item = m_queue[0].m_item;
	m_queue.erase(m_queue.begin());
	m_nPackets--;
	m_nBytes -= item->GetSize();
	std::cout<<"Inside Deque MnPackets : "<<m_nPackets<<" \n";
	return item;
}

QueueSize 
PfabmarInternalQueue::GetCurrentSize() const
{
	NS_LOG_FUNCTION (this);
	//uint32_t sum = 0;
	//for(uint32_t i = 0; i < m_queue.size(); i++){
	//	sum += m_queue[i].m_item->GetSize();
	//}
    	if (m_maxSize.GetUnit() == QueueSizeUnit::PACKETS)
    	{
    	    return QueueSize(QueueSizeUnit::PACKETS, m_nPackets);
    	}
    	if (m_maxSize.GetUnit() == QueueSizeUnit::BYTES)
    	{
    	    return QueueSize(QueueSizeUnit::BYTES, m_nBytes);
    	}
    	NS_ABORT_MSG("Unknown queue size unit");
    //return QueueSize(QueueSizeUnit::BYTES, sum);
}

QueueSize
PfabmarInternalQueue::GetMaxSize() const 
{
	NS_LOG_FUNCTION (this);
	return m_maxSize;
}

bool
PfabmarInternalQueue::SetMaxSize(QueueSize size)
{
	NS_LOG_FUNCTION (this);
	m_maxSize = size;
	return true;
}


/************************************/
/***** pFabric Queue Item ******/
/************************************/

PfabmarQueueItem::PfabmarQueueItem(Ptr<QueueDiscItem> item, uint16_t flowid, uint32_t priority) 
{
	m_item = item;
	m_flowId = flowid;
	m_priority = priority;
}


PfabmarQueueItem::~PfabmarQueueItem() 
{
	NS_LOG_FUNCTION (this);
	m_item = nullptr;
}


} // namespace ns3
