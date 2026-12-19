/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * MarketQueueDisc: DMart per-port auction scheduler (strict-priority variant). Every
 * AuctionDuration microseconds the switch clears a (k+1)-th-price auction over the bids
 * carried in TcpOptionBid PROBE packets seen during the slot: the k highest bidders
 * (attribute OverCom = k) become winners for the next slot and the (k+1)-th bid is the
 * clearing price. Data packets of winners are re-marked WIN and placed in queue 1;
 * losers are marked LOSE, record lose_hop = this hop, and go to queue 2; probes/SYN/ACKs
 * use control queue 0. The option's price field is rewritten to max(price so far, local
 * second price) so the sender learns the path price; USH (ultra-short) data may pre-empt
 * the lowest winner. Mode 0 forwards bid-minus-price (surplus) to downstream hops, non-
 * zero Mode forwards the raw bid.
 */

#include "market-queue-disc.h"

#include "ns3/drop-tail-queue.h"
#include "ns3/log.h"
#include "ns3/tcp-option.h"
#include "ns3/tcp-option-bid.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("MarketQueueDisc");

NS_OBJECT_ENSURE_REGISTERED(MarketQueueDisc);

TypeId
MarketQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::MarketQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("TrafficControl")
            .AddConstructor<MarketQueueDisc>()
            .AddAttribute("MaxSize",
                          "The max queue size",
                          QueueSizeValue(QueueSize("100p")),
                          MakeQueueSizeAccessor(&QueueDisc::SetMaxSize, &QueueDisc::GetMaxSize),
                          MakeQueueSizeChecker())
            .AddAttribute("AuctionDuration",
                          "Time slot for each auction in microseconds",
           		   IntegerValue(10),
            		   MakeIntegerAccessor(&MarketQueueDisc::m_Tdelta),
            		   MakeIntegerChecker<int64_t>(0, 1000000))
            .AddAttribute("OverCom",
                          "Default overcommitment",
           		   UintegerValue(1),
            		   MakeUintegerAccessor(&MarketQueueDisc::m_oversub_default),
            		   MakeUintegerChecker<uint32_t>(0, 100))
            .AddAttribute("ID",
                          "Queue ID - in terms of node",
           		   UintegerValue(400),
            		   MakeUintegerAccessor(&MarketQueueDisc::m_id),
            		   MakeUintegerChecker<uint32_t>(0, 1000000))
            .AddAttribute("Mode",
                          "Select the payment ad bid mode",
           		   UintegerValue(1),
            		   MakeUintegerAccessor(&MarketQueueDisc::m_mode),
            		   MakeUintegerChecker<uint32_t>(0, 4))
            .AddTraceSource("AuctionStatus",
                            "Current Auction status at switches",
                            MakeTraceSourceAccessor(&MarketQueueDisc::m_traceAuction),
                            "ns3::MarketQueueDisc::AuctionTracedCallback");

    return tid;
}

MarketQueueDisc::MarketQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::MULTIPLE_QUEUES)
{
    NS_LOG_FUNCTION(this);
}

MarketQueueDisc::~MarketQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

void
MarketQueueDisc::InitializeParams()
{
    m_oversub = m_oversub_default;
    m_queue_occupancy = 0;
    m_curr_max.resize(m_oversub+1, auction_record{0,0,0});
    m_reg_max.resize(m_oversub+1, auction_record{0,0,0});
    m_buffer.resize(m_oversub+1, 0);
    m_grey.resize(m_oversub, 0);
    m_this_auction_tstamp = ns3::Simulator::Now().GetMicroSeconds(); 
    NS_LOG_FUNCTION(this);
}


bool
MarketQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
    //std::cout<<"Starting Enque of market for queue " << m_id <<" oversub_Default: " << m_oversub_default << " oversub_Current: " << m_oversub <<" \n";
    NS_LOG_FUNCTION(this << item);

    // Extract the packet from the queue item
    Ptr<Packet> packet = item->GetPacket(); 
    uint32_t initsize = packet->GetSize();
    //std::cout<<"DEBUG : Packet size before enque : "<<packet->GetSize()<<" \n";

    TcpHeader otcpHeader, tcpHeader;

    packet->PeekHeader(otcpHeader); 
    //std::cout << packet->ToString() << " Timestamp : " << ns3::Simulator::Now().GetSeconds() << std::endl;
    //std::cout<<"DEBUG : I peeked the header before enque : "<<packet->GetSize()<<" \n";

    uint32_t queue_index = 2;
    uint8_t tcpflags_syn = otcpHeader.GetFlags() & TcpHeader::SYN ;
    uint8_t tcpflags_ack = otcpHeader.GetFlags() & TcpHeader::ACK ;
    uint8_t tcpflags_rst = otcpHeader.GetFlags() & TcpHeader::RST ;
    uint8_t tcpflags_fin = otcpHeader.GetFlags() & TcpHeader::FIN ;

    if (((otcpHeader.GetAckNumber()).GetValue() > 1) || ((tcpflags_syn > 0) && (tcpflags_ack > 0))) 
    {
	queue_index = 0;
	//std::cout<< "Got a SYN/ACK/RST/FIN packet \n";
    }
    

 
    if (queue_index == 0) 
    {
    	if (GetInternalQueue(queue_index)->GetCurrentSize() + item > GetInternalQueue(queue_index)->GetMaxSize())
    	{
    	    NS_LOG_LOGIC("Queue full -- dropping pkt");
    	    DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
    	    return false;
    	}
	 bool retval = GetInternalQueue(queue_index)->Enqueue(item);
	 return retval;
    }

    bool drop_pkt = false;

    // Continue the processing if the packet size is enough to contain TCP header
    //if (packet->GetSize() >= 28) 
    //{ 
	// 3. Check if the current auction timer has expired 
    uint32_t active_flows = 0;
    uint32_t send_flows = m_oversub;
    int64_t curr_tstamp = ns3::Simulator::Now().GetMicroSeconds();
    if (curr_tstamp - m_this_auction_tstamp > m_Tdelta) 
    {
    
    	// Register the new wining and losing bids with the auction
    	for (uint32_t iy = 0; iy < m_oversub+1; iy++) 
    	{
    		//std::cout<<"!!!!!!!!!PREVAUCTION!!!!!!!! queue : "<< m_queue_occupancy <<" Bids: " << m_reg_max[iy].flowid << " " << m_reg_max[iy].bid<< "\n" ;
    
    		m_reg_max[iy].bid = m_curr_max[iy].bid;
    		m_reg_max[iy].flowid = m_curr_max[iy].flowid;
    		m_reg_max[iy].appid = m_curr_max[iy].appid;
    		
    		m_this_auction_tstamp = curr_tstamp;
    		
    		m_curr_max[iy].bid = 0;
    		m_curr_max[iy].flowid = 0;
    		m_curr_max[iy].appid = 0;
    		
    		
    		//std::cout<<"!!!!!!!!!AUCTION!!!!!!!! queue : "<< m_queue_occupancy <<" Bids: " << m_reg_max[iy].flowid << " " << m_reg_max[iy].bid<< "\n" ;
    		m_buffer[iy] = 0;
    
    	}
    	
    	
    
    	//if ((m_queue_occupancy < m_oversub_default*30) && (m_reg_max[m_oversub].bid != 0))
    	//	m_oversub = m_oversub_default + 1;
    	//else
    	//	m_oversub = m_oversub_default;
    
    	//m_oversub = std::min<uint32_t>(m_oversub, m_oversub_default+3);
    	//m_oversub = std::max<uint32_t>(m_oversub_default, m_oversub);
    
    	m_queue_occupancy = 0;
    }

    // Check if the packet is data or ACK packet
    // All processing should only be on data or probe packets
    // The headers shoudl have the bidding information of the sender
    if ((otcpHeader.GetSerializedSize() >= 28) && ((otcpHeader.GetAckNumber()).GetValue() <= 1) && (otcpHeader.HasOption(TcpOption::BID))) 
    { 

    	  // 1. Extract the bid and auction flags from the header for modification
        packet->RemoveHeader(tcpHeader);
        Ptr<const TcpOptionBid> tcp_bid;
        tcp_bid = DynamicCast<const TcpOptionBid>(tcpHeader.GetOption(TcpOption::BID));

    	uint32_t bidi = tcp_bid->GetBid();
    	uint16_t datareq = tcp_bid->GetDataReq();
        uint16_t fid = tcp_bid->GetFlowId();
        uint16_t aid = tcp_bid->GetAppId();
        uint8_t auction_flags = (tcp_bid->GetAuctionFlag() & TcpOptionBid::WIN);
        uint8_t is_probe = (tcp_bid->GetAuctionFlag() & TcpOptionBid::PROBE);
        uint8_t is_grey = (tcp_bid->GetAuctionFlag() & TcpOptionBid::GREY);
        uint8_t is_ush = (tcp_bid->GetAuctionFlag() & TcpOptionBid::USH);
        // Hop for *this* switch: PeekNextCurrHop (cannot mutate Ptr<const TcpOptionBid>).
        uint8_t curr_hop = tcp_bid->PeekNextCurrHop();
        uint8_t lose_hop = tcp_bid->GetLoseHop();
        uint8_t grey_hop = tcp_bid->GetGreyHop();

        //std::cout << "\nFlow : " << fid << " App : " << aid << " " << otcpHeader.GetSequenceNumber().GetValue() <<" Checking at the switch before doing anything : Auction status : " << auction_flags <<" isProbe : " << is_probe <<" Bid : " << bidi <<" Curr hop : " << static_cast<uint32_t>(curr_hop) <<" Grey hop : " << static_cast<uint32_t>(grey_hop) <<" \n";

        // 2. Match the bid and flow id against the current auction winner
        bool valid_fid = false;
        bool valid_aid = false;
        uint32_t valid_index = 0;
        uint32_t valid_aindex = 0;
        bool pers_fid = false;
        uint32_t pers_id = 0;
        uint32_t newbid = bidi;
        uint32_t newflag = static_cast<uint32_t>(auction_flags);
        uint16_t payment = 0;

        if ((auction_flags > 0) && (bidi > 0) && (curr_hop >= grey_hop)) 
        {
		//std::cout<<"Entered the arena \n";
		for (uint32_t iy = 0; iy < m_oversub; iy++) 
		{ 
     			//std::cout<<"Debug . Bid : " << m_reg_max[iy].bid <<" Flow id : " << m_reg_max[iy].flowid << " App id : " << m_reg_max[iy].appid <<  "\n";

     			// Search for the winner or a vacant space if any
	     		if((m_reg_max[iy].flowid == fid) && (fid > 0)) 
			{
				valid_fid = true;
				valid_index = iy;
				break;
			}
			else if ((m_reg_max[iy].appid == aid) && (aid > 0))
			{
				valid_aid = true;
				valid_aindex = iy;
			}
	     	else if (m_reg_max[iy].bid == 0) 
			{
				if ((tcpflags_rst == 0) && (tcpflags_fin == 0)) {
					m_reg_max[iy].bid = bidi;
					m_reg_max[iy].flowid = fid;
					m_reg_max[iy].appid = aid;
					//std::sort(m_reg_max.begin(), m_reg_max.end(),  [](const auction_record& a, const auction_record& b) {  return a.bid > b.bid; });
					valid_fid = true;
					valid_aid = true;
					valid_index = iy;
					valid_aindex = iy;
	      				break;
				}
			}    
		}

		// If the packet is from a winner flow
		if (valid_fid) 
		{
		
			// This is not very accurate, what is next index is flow of the same app?
			// But it seems rare so ignore for now	
			payment = m_reg_max[valid_index+1].bid;
			if (m_mode == 0)
				newbid = bidi - m_reg_max[m_oversub].bid;
			else
				newbid = bidi;
			
			newflag = 1;
			if (is_probe == 0){
	      			m_buffer[valid_index]++;
				m_grey[valid_index] = 0;
			}
			else {
				if(is_grey > 0) {
					m_grey[valid_index] = 1;
				}
			}
			
			if ((tcpflags_rst > 0) || (tcpflags_fin > 0)) {
				m_reg_max[valid_index].bid = 0;
				m_reg_max[valid_index].flowid = 0;
				m_reg_max[valid_index].appid = 0;
				std::sort(m_reg_max.begin(), m_reg_max.end(),  [](const auction_record& a, const auction_record& b) {  return a.bid > b.bid; });

			}

		}
		else if (valid_aid)
		{
			// The flow didn't win but belongs to a winner application. 
			// Then the observed bid by the application is second highest bid
			payment = m_reg_max[valid_aindex+1].bid;
			//newbid = 0;
			newflag = 0;
			lose_hop = curr_hop;


		}
        	else 
		{
			payment = m_reg_max[m_oversub-1].bid;
			// If it is a datapacket and is extremely urgent, then let it pass nonetheless
			//if ((bidi > 995) && (is_probe == 0)) 
			if ((is_ush > 0) && (is_probe == 0))
			//if (is_ush > 0)
			{
				NS_LOG_DEBUG("Got an urgent auction Flow : " << fid << "Bid : " << bidi);
				if (m_mode == 0)
					newbid = bidi - m_reg_max[m_oversub-1].bid;
				else
					newbid = bidi;
				newflag = 1;
				valid_fid = true;
				//payment = m_reg_max[m_oversub-1].bid; // TODO overestimates negative externality
				payment = m_reg_max[m_oversub].bid; // TODO underestimates negative externality
			
				// The link prices change
				//if (m_reg_max[m_oversub].bid < bidi) 
				m_reg_max[m_oversub].flowid = m_reg_max[m_oversub-1].flowid;
				m_reg_max[m_oversub].appid = m_reg_max[m_oversub-1].appid;
				m_reg_max[m_oversub].bid = m_reg_max[m_oversub-1].bid;
				m_reg_max[m_oversub-1].flowid = fid;
				m_reg_max[m_oversub-1].appid = aid;
				m_reg_max[m_oversub-1].bid = bidi;
	      			//m_buffer[valid_index]++;
			  
			}

			// If the link price was zero, then change the price
			else if((m_reg_max[m_oversub].flowid == 0) && (bidi < m_reg_max[m_oversub-1].bid))
			{
				m_reg_max[m_oversub].flowid = fid;
				m_reg_max[m_oversub].appid = aid;
				m_reg_max[m_oversub].bid = bidi;
				//newbid = 0;
				newflag = 0;
				lose_hop = curr_hop;
			}
			// Otherwise just a loser packet
			else
			{
				//newbid = 0;
				newflag = 0;
				lose_hop = curr_hop;
			}
		}

		// If it was a data packet of a losing flow, then just drop it
		//if ((newflag == 0) && (is_probe == 0))
		//	drop_pkt = true;

		// Update the running maximum of bids and flowids
		// Insert the current packet's bid into the list and pop the smallest bid out
		if (is_probe > 0) { // Register bid only if a probe
			for (uint32_t iy = 0; iy < m_curr_max.size(); iy++)
			{
				if (fid == m_curr_max[iy].flowid) 
				{
					pers_fid = true;
					pers_id = iy;
					if ((tcpflags_rst > 0) || (tcpflags_fin > 0)) {
						m_curr_max[iy].bid = 0;
						m_curr_max[iy].flowid = 0;
						m_curr_max[iy].appid = 0;
					}
					else {
						m_curr_max[iy].bid = bidi;
					}
					break;
				}
			}

			auction_record extra(0,0,0);
			if (!pers_fid) {
			      if ((tcpflags_rst == 0) && (tcpflags_fin == 0)) {
			      	extra.bid = bidi;
			      	extra.flowid = fid;
			      	extra.appid = aid;
			      }
			}

			m_curr_max.push_back(extra);
			//std::sort(m_curr_max.begin(), m_curr_max.end(),  [](const auction_record& a, const auction_record& b) {
			//        return a.bid > b.bid; // 'a' comes before 'b' if a.bid is larger
			//    });
			std::sort(m_curr_max.begin(), m_curr_max.end(), [](const auction_record& a, const auction_record& b) {
				if (a.bid != b.bid)
				{
					return a.bid > b.bid;       // primary: higher bid first
				}
				return a.flowid < b.flowid;      // tie-break: lower (older) flowid first --
			});
			// Keep the curr max to be of length = m_oversub
			m_curr_max.pop_back();
		}
      	
		if(valid_fid && (is_probe == 0))
			m_queue_occupancy = m_queue_occupancy + 1;

       } // auction_Flag > 0 IF
       else 
	{
		// Setting the auction flag to zero
		//newflag = 0;	
		// Here is the twist, what if another flow of the same app present?
		for (uint32_t iy = 0; iy < m_oversub; iy++) 
		{ 
     			//std::cout<<"Debug . Bid : " << m_reg_max[iy].bid <<" Flow id : " << m_reg_max[iy].flowid << "\n";

			if ((m_reg_max[iy].appid == aid) && (aid > 0))
			{
				valid_aid = true;
				valid_aindex = iy;
				break;
			}
  
		}

		if (valid_aid)
			payment =  m_reg_max[valid_aindex+1].bid;
		
		else {
			payment =  m_reg_max[m_oversub-1].bid;
		}

        bool blocked = true;
        // Here, I will check if I am even a possible winner or not 
		for (uint32_t iy = 0; iy < m_oversub; iy++) 
		{ 
            if (m_reg_max[iy].bid < bidi)
            {
                blocked = false;
                break;
            }
		}
        if (blocked)
        {
            // If blocked, update the lost hop
            lose_hop = curr_hop;
        }
	}


	// Processing of bid of the packet is complete now
	//std::cout<<"New bid : " << newbid << " PRice : " << m_reg_max[m_oversub].bid << " \n";
	if (is_probe != 0)
		queue_index = 0;
	// If the packet is from within oversub_default
	else if (valid_fid)
	{
		//queue_index = (valid_index < m_oversub_default) ? 1 : 2;
		queue_index = 1;
	}
	else
		queue_index = 2;


	if (tcpflags_syn > 0)
		queue_index = 0;


	// 4. Add the modified header back to the packet now
	const TcpHeader outgoingTcpHeader(tcpHeader, newbid, std::max<uint16_t>(datareq, payment), tcp_bid->GetFlowId(), tcp_bid->GetAppId(),  (is_probe | newflag | is_grey | is_ush | (grey_hop << 4)), curr_hop, lose_hop);
	packet->AddHeader(outgoingTcpHeader);
	//std::cout<<"DEBUG : Packet size after enque : "<<packet->GetSize()<<" \n";
	uint32_t finsize = packet->GetSize();
	if (initsize != finsize) {
	 NS_LOG_DEBUG("WARN : The packet sizes did not match : " <<initsize <<" " << finsize);
	}
	
	
	//packet->EnablePrinting();
	//std::cout<<"This is how the new header::::::::::::::::::: \n";
	//std::cout<<"\n";
	//std::cout<<"Done printing\n";
	//std::cout << "Flow : " << fid << " " << outgoingTcpHeader.GetSequenceNumber().GetValue() <<" Checking at the switch AFTER doing anything : Auction status : " << newflag <<" Bid : " << newbid <<" queue_index : " << queue_index << " Payment : " << std::max<uint16_t>(datareq, payment) << " \n";


    } // the header if


    if (GetInternalQueue(queue_index)->GetCurrentSize() + item > GetInternalQueue(queue_index)->GetMaxSize())
    {
	//std::cout<<"Dropping probe/data packet in queue_index : " << queue_index << " Max size : " << GetInternalQueue(queue_index)->GetMaxSize() << " Current size : " << GetInternalQueue(queue_index)->GetCurrentSize() << packet->ToString() << " Timestamp : " << ns3::Simulator::Now().GetSeconds() << "\n";
        NS_LOG_LOGIC("Queue full -- dropping pkt");
        DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
        return false;
    }

    bool retval = GetInternalQueue(queue_index)->Enqueue(item);


    //std::cout<<"Exiting Enque : " << m_id << " PAckets : " << GetInternalQueue(queue_index)->GetNPackets() << " \n";


    NS_LOG_LOGIC("Number packets " << GetInternalQueue(0)->GetNPackets());
    NS_LOG_LOGIC("Number bytes " << GetInternalQueue(0)->GetNBytes());

    m_traceAuction(m_reg_max[0].bid, m_reg_max[1].bid, m_reg_max[0].flowid, m_curr_max[0].bid, m_curr_max[1].bid, m_curr_max[0].flowid, m_curr_max[1].flowid);
    return retval;
}

Ptr<QueueDiscItem>
MarketQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);
    Ptr<QueueDiscItem> item;
    if (GetInternalQueue(0)->GetNPackets() > 0) 
    {
	item = GetInternalQueue(0)->Dequeue();
    }
    else if (GetInternalQueue(1)->GetNPackets() > 0)
    {	
   	item = GetInternalQueue(1)->Dequeue();
    }
    else
    {	
   	item = GetInternalQueue(2)->Dequeue();

    	if (!item)
    	{
        	NS_LOG_LOGIC("Queue empty");
        	return nullptr;
    	}
    }

    	// 0. Extract the headers, the appids, the prices and update all the counters
    Ptr<Packet> packet = item->GetPacket(); 
    TcpHeader tcpHeader;
    packet->PeekHeader(tcpHeader);
    //std::cout<<"DEBUG : Packet size before deque : "<<packet->GetSize()<<" \n";
    if ((tcpHeader.GetAckNumber()).GetValue() == 1) { 
    	//std::cout<<"This is how the TCP header looks like on DEQUE ::::::::::::::::::: \n";
    	//std::cout << packet->ToString() << " Timestamp : " << ns3::Simulator::Now().GetSeconds() << std::endl;
    	//std::cout<<"Done printing\n";
    }
    //std::cout<<"DEBUG : Packet size after deque : "<<packet->GetSize()<<" \n";
    //std::cout<<"Exiting Deque\n";
    return item;
}

Ptr<const QueueDiscItem>
MarketQueueDisc::DoPeek()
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
MarketQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("MarketQueueDisc cannot have classes");
        return false;
    }

    if (GetNPacketFilters() > 0)
    {
        NS_LOG_ERROR("MarketQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        // add separate DropTail queue for Data and Ack packets
	// 0 : PROBE/SYN/ACK queue
        AddInternalQueue(
            CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(QueueSize("500p"))));
	// 1 : core winners queue 
        AddInternalQueue(
            CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(GetMaxSize())));
	// 2 : losers queue 
        AddInternalQueue(
            CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(GetMaxSize())));

    }

    if (GetNInternalQueues() < 1)
    {
        NS_LOG_ERROR("MarketQueueDisc needs 3 internal queues (control, winners, losers)");
        return false;
    }

    return true;
}


auction_record::auction_record()
    : bid(0),
      flowid(0),
      appid(0)
{
}

auction_record::auction_record(uint32_t mybid, uint16_t myfid, uint16_t myaid)
    : bid(mybid),
      flowid(myfid),
      appid(myaid)
{
}

auction_record::auction_record(const auction_record& h)
    : bid(h.bid),
      flowid(h.flowid),
      appid(h.appid)
{
}

} // namespace ns3
