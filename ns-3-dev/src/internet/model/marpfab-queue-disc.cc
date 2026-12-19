/*
 * Copyright (c) 2025 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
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

NS_LOG_COMPONENT_DEFINE ("MarpfabQueueDisc");

NS_OBJECT_ENSURE_REGISTERED (MarpfabQueueDisc);

TypeId MarpfabQueueDisc::GetTypeId()
{
	static TypeId tid = TypeId ("ns3::MarpfabQueueDisc")
		.SetParent<QueueDisc> ()
		.SetGroupName ("MarketpFab")
		.AddConstructor<MarpfabQueueDisc> ()
		.AddAttribute ("MaxSize",
				"The max queue size",
				QueueSizeValue(QueueSize("100p")),
				MakeQueueSizeAccessor(&MarpfabQueueDisc::SetMaxSize, &MarpfabQueueDisc::GetMaxSize),
				MakeQueueSizeChecker ());
	return tid;
}

bool
MarpfabQueueDisc::SetMaxSize(QueueSize size)
{
	QueueDisc::SetMaxSize(size);
	return m_internalQueue->SetMaxSize(size);
}

QueueSize
MarpfabQueueDisc::GetMaxSize() const {
	return QueueDisc::GetMaxSize();
}

MarpfabQueueDisc::MarpfabQueueDisc()
	 : QueueDisc(QueueDiscSizePolicy::SINGLE_INTERNAL_QUEUE) 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = CreateObject<pFabricInternalQueue> ();
}


MarpfabQueueDisc::~MarpfabQueueDisc() 
{
	NS_LOG_FUNCTION (this);
	m_internalQueue = nullptr;
}

bool
MarpfabQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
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
MarpfabQueueDisc::DoDequeue()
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
MarpfabQueueDisc::DoPeek()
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
MarpfabQueueDisc::CheckConfig()
{
	NS_LOG_FUNCTION (this);
	if (GetNQueueDiscClasses () > 0)
	{
		NS_LOG_ERROR ("MarpfabQueueDisc cannot have classes");
		return false;
	}

	if (GetNPacketFilters () > 0)
	{
		NS_LOG_ERROR ("MarpfabQueueDisc needs no packet filter");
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
		NS_LOG_ERROR ("MarpfabQueueDisc needs 1 internal queue");
		return false;
	}

	return true;
}

void
MarpfabQueueDisc::InitializeParams()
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
	std::cout<<"Starting Enque of market for queue " << m_id <<" oversub_Default: " << m_oversub_default << " oversub_Current: " << m_oversub <<" \n";
	NS_LOG_FUNCTION(this << item);
	
	// Extract the packet from the queue item
	Ptr<Packet> packet = item->GetPacket(); 
	uint32_t initsize = packet->GetSize();


 	uint32_t pkt_rank = 0;
	//std::cout<<"DEBUG : Packet size before enque : "<<packet->GetSize()<<" \n";
	
	TcpHeader otcpHeader, tcpHeader;
	
	packet->PeekHeader(otcpHeader); 
	std::cout << packet->ToString() << " Timestamp : " << ns3::Simulator::Now().GetSeconds() << std::endl;
	//std::cout<<"DEBUG : I peeked the header before enque : "<<packet->GetSize()<<" \n";
	
	uint8_t tcpflags_syn = otcpHeader.GetFlags() & TcpHeader::SYN ;
	uint8_t tcpflags_ack = otcpHeader.GetFlags() & TcpHeader::ACK ;
	uint8_t tcpflags_rst = otcpHeader.GetFlags() & TcpHeader::RST ;
	uint8_t tcpflags_fin = otcpHeader.GetFlags() & TcpHeader::FIN ;

	if (((otcpHeader.GetAckNumber()).GetValue() > 1) || ((tcpflags_syn > 0) && (tcpflags_ack > 0))) 
	{
	    pkt_rank = 0;
	    //std::cout<< "Got a SYN/ACK/RST/FIN packet \n";
	}

	if ((otcpHeader.GetSerializedSize() >= 28) && ((otcpHeader.GetAckNumber()).GetValue() <= 1) && (otcpHeader.HasOption(TcpOption::BID))) 
	{ 
    		// 1. Extract the bid and auction flags from the header for modification
        	packet->RemoveHeader(tcpHeader);
        	Ptr<const TcpOptionBid> tcp_bid;
        	tcp_bid = DynamicCast<const TcpOptionBid>(tcpHeader.GetOption(TcpOption::BID));

    		uint32_t bidi = tcp_bid->GetBid();
    		uint16_t datareq = tcp_bid->GetDataReq();
        	uint16_t fid = tcp_bid->GetFlowId();
        	//uint8_t auction_flags = (tcp_bid->GetAuctionFlag() & TcpOptionBid::WIN);
        	//uint8_t is_probe = (tcp_bid->GetAuctionFlag() & TcpOptionBid::PROBE);
        	//uint8_t is_grey = (tcp_bid->GetAuctionFlag() & TcpOptionBid::GREY);
        	int64_t curr_tstamp = ns3::Simulator::Now().GetMicroSeconds();

        	std::cout << "Flow : " << fid << " " << otcpHeader.GetSequenceNumber().GetValue() <<" Checking at the switch before doing anything : Auction status : " << auction_flags <<" isProbe : " << is_probe <<" Bid : " << bidi <<" \n";

        	// 2. Match the bid and flow id against the current auction winner
        	bool valid_fid = false;
        	uint32_t valid_index = 0;
        	bool pers_fid = false;
        	uint32_t pers_id = 0;
        	uint32_t newbid = bidi;
        	//uint32_t newflag = static_cast<uint32_t>(auction_flags);
        	uint16_t payment = 0;

		auto it = std::find(m_winfids.begin(), m_winfids.end(), fid);
		auto ia = std::find(m_currfids.begin(), m_currfids.end(), fid);


		if (it != m_winfids.end()) {
			valid_fid = true;
			valid_index = std::distance(m_winfids.begin(), it); 
			payment = m_winbids[valid_index+1].bid;	
			// bid will always be one length higher than fids
			
		}
		else {
			valid_fid = false;
			payment = 0;
		}
	
		
		// Register bids
		if (ia != (m_curr.fids).end()) {
			uint32_t index = std::distance(m_currfids.begin(), ia); 
			m_currbids[index] = bidi;	
			
		}
		else {
			m_currfids.push_back(fid);
			m_currbids.push_back(bidi);
			// currbids always the same length as flow ids 
		}

		// Now sort? or should I sort later? Let's sort later

			
		if (curr_tstamp - m_this_auction_tstamp > m_Tdelta) {
			m_winfids.clear();
			m_winbids.clear();

    			std::vector<std::pair<uint32_t, uint16_t>> combined;
    			for (uint32_t i = 0; i < m_currfids.size(); i++) {
        			combined.push_back({m_currbids[i], m_currfids[i]});
    			}

    			std::sort(combined.begin(), combined.end(), [](const auto& a, const auto& b) {
        			return a.first > b.first;
    			});			

    			for (uint32_t i =0 ; i < m_currfids.size(); i++) {
				m_winbids.push_back(combined[i].first);
				m_winfids.push_back(combined[i].second);
			}
			m_windbids.push_back(0);
			


		}

		m_curr_max.push_back(extra);
		std::sort(m_curr_max.begin(), m_curr_max.end(),  [](const auction_record& a, const auction_record& b) {
		        return a.bid > b.bid; // 'a' comes before 'b' if a.bid is larger
		    });
		
		


	}

	NS_LOG_FUNCTION (this << item);
        std::cout<<"Entering pfabric enque \n ";
	uint32_t itemPriority = 1;
	uint16_t fid = 0;
	Ptr<Packet> packet = item->GetPacket();
      	std::cout << packet->ToString() << std::endl;
	TcpHeader tcpHeader;
        uint8_t tcpflags_syn = tcpHeader.GetFlags() & TcpHeader::SYN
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
pFabricInternalQueue::DoDequeue()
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
