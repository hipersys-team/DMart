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

NS_LOG_COMPONENT_DEFINE ("pFabricQueueDisc");

NS_OBJECT_ENSURE_REGISTERED (pFabricQueueDisc);

TypeId pFabricQueueDisc::GetTypeId()
{
	static TypeId tid = TypeId ("ns3::pFabricQueueDisc")
		.SetParent<QueueDisc> ()
		.SetGroupName ("pFabric")
		.AddConstructor<pFabricQueueDisc> ()
		.AddAttribute ("MaxSize",
				"The max queue size",
				QueueSizeValue(QueueSize("100p")),
				MakeQueueSizeAccessor(&pFabricQueueDisc::SetMaxSize, &pFabricQueueDisc::GetMaxSize),
				MakeQueueSizeChecker ());
	return tid;
}

bool
pFabricQueueDisc::SetMaxSize(QueueSize size)
{
	QueueDisc::SetMaxSize(size);
	return m_internalQueue->SetMaxSize(size);
}

QueueSize
pFabricQueueDisc::GetMaxSize() const {
	return QueueDisc::GetMaxSize();
}

pFabricQueueDisc::pFabricQueueDisc()
	 : QueueDisc(QueueDiscSizePolicy::SINGLE_INTERNAL_QUEUE) 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = CreateObject<pFabricInternalQueue> ();
}


pFabricQueueDisc::~pFabricQueueDisc() 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = nullptr;
}

bool
pFabricQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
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
pFabricQueueDisc::DoDequeue()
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
pFabricQueueDisc::DoPeek()
{
	NS_LOG_FUNCTION (this);
	Ptr<const QueueDiscItem> item = GetInternalQueue(0)->Peek();
	if (!item)
	{
		NS_LOG_LOGIC ("Queue empty");
		return nullptr;
	}

	return item;
}

bool
pFabricQueueDisc::CheckConfig()
{
	NS_LOG_FUNCTION (this);
	if (GetNQueueDiscClasses () > 0)
	{
		NS_LOG_ERROR ("pFabricQueueDisc cannot have classes");
		return false;
	}

	if (GetNPacketFilters () > 0)
	{
		NS_LOG_ERROR ("pFabricQueueDisc needs no packet filter");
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
		NS_LOG_ERROR ("pFabricQueueDisc needs 1 internal queue");
		return false;
	}

	return true;
}

void
pFabricQueueDisc::InitializeParams()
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

pFabricInternalQueue::pFabricInternalQueue()
{
	NS_LOG_FUNCTION (this);
	m_maxSize = QueueSize (QueueSizeUnit::PACKETS, 1000);
	m_nPackets = 0;
	m_nBytes = 0;
}

pFabricInternalQueue::~pFabricInternalQueue()
{
	NS_LOG_FUNCTION (this);
}


Ptr<QueueDiscItem>
pFabricInternalQueue::DoEnqueue(Ptr<QueueDiscItem> item)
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
	if(tcpHeader.GetFlags() & TcpHeader::FIN)
	{ // only a FIN or empty ACK packets. 
		itemPriority = 1;
	}
	//else 

      	//std::cout<<"This is how the TCP header looks like on ENQUE ::::::::::::::::::: \n";
      	//std::cout << packet->ToString() << std::endl;
	//std::cout<<"Done printing ::::::::::::::::::: \n";
	pFabricQueueItem pItem = pFabricQueueItem(item, fid, itemPriority);

	Ptr<QueueDiscItem> toBeDroppedItem = nullptr;
	bool dropFlag = false;
	bool found = false;
	uint32_t index = 0;
	uint32_t maxelement = 0;
	if (GetCurrentSize () + item > GetMaxSize ()) {
		dropFlag = true;
		NS_LOG_LOGIC ("Queue full -- dropping pkt");
		for(uint32_t i = 0; i < m_queue.size() ; i++){
			if((m_queue[i].m_priority > maxelement)) {
				index = i;
				maxelement = m_queue[i].m_priority;
				//found = true;
				//break;
			}
		}
		if ((maxelement > itemPriority) && (m_queue[index].m_flowId != fid))
		{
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
		//std::cout<<"Inside else MnPackets : "<<m_nPackets<<" \n";
		m_nBytes += item->GetSize();
	}

	m_queue.push_back(pItem);
	// TODO : Sort the queue in decreasing order of priority - Sanjoli
	std::stable_sort(m_queue.begin(), m_queue.end(),  [](const pFabricQueueItem& a, const pFabricQueueItem& b) {
                  return (a.m_priority < b.m_priority) && (a.m_flowId != b.m_flowId); // 'a' comes before 'b' if a.priority is smaller
              });
	for(uint32_t i = 0; i < m_queue.size() ; i++){

	}

	if(dropFlag){
		Ptr<Packet> packet1 = toBeDroppedItem->GetPacket();
		TcpHeader newheader;
		packet1->PeekHeader(newheader);
    		if (newheader.HasOption(TcpOption::BID))
    		{
        		Ptr<const TcpOptionBid> new_bid;
        		new_bid = DynamicCast<const TcpOptionBid>(newheader.GetOption(TcpOption::BID));
		}
		return toBeDroppedItem;
	}
	return NULL; // successfully enqueuing the item. No packet has been dropped. 
}


Ptr<QueueDiscItem>
pFabricInternalQueue::DoDequeue()
{
	if(m_nPackets.Get() == 0)
		return nullptr;

	Ptr<QueueDiscItem> item = m_queue[0].m_item;
	m_queue.erase(m_queue.begin());
	m_nPackets--;
	m_nBytes -= item->GetSize();
	return item;
}

QueueSize 
pFabricInternalQueue::GetCurrentSize() const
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
pFabricInternalQueue::GetMaxSize() const 
{
	NS_LOG_FUNCTION (this);
	return m_maxSize;
}

bool
pFabricInternalQueue::SetMaxSize(QueueSize size)
{
	NS_LOG_FUNCTION (this);
	m_maxSize = size;
	return true;
}


/************************************/
/***** pFabric Queue Item ******/
/************************************/

pFabricQueueItem::pFabricQueueItem(Ptr<QueueDiscItem> item, uint16_t flowid, uint32_t priority) 
{
	m_item = item;
	m_flowId = flowid;
	m_priority = priority;
}


pFabricQueueItem::~pFabricQueueItem() 
{
	NS_LOG_FUNCTION (this);
	m_item = nullptr;
}


} // namespace ns3
