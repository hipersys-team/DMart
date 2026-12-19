/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "numcc-queue-disc.h"

#include "ns3/drop-tail-queue.h"
#include "ns3/log.h"
#include "ns3/object-factory.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NumccQueueDisc");

NS_OBJECT_ENSURE_REGISTERED(NumccQueueDisc);

TypeId
NumccQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NumccQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("TrafficControl")
            .AddConstructor<NumccQueueDisc>()
            .AddAttribute("MaxSize",
                          "The max queue size",
                          QueueSizeValue(QueueSize("1000p")),
                          MakeQueueSizeAccessor(&QueueDisc::SetMaxSize, &QueueDisc::GetMaxSize),
                          MakeQueueSizeChecker());
    return tid;
}

NumccQueueDisc::NumccQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::SINGLE_INTERNAL_QUEUE)
{
    NS_LOG_FUNCTION(this);
}

NumccQueueDisc::~NumccQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

bool
NumccQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
    NS_LOG_FUNCTION(this << item);

    if (GetCurrentSize() + item > GetMaxSize())
    {
        NS_LOG_LOGIC("Queue full -- dropping pkt");
        DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
        return false;
    }
    // Anos -  Right now there is a single internal queue, so let's just have fun with it
    bool retval = GetInternalQueue(0)->Enqueue(item);

    // 0. Extract the headers, the appids, the prices and update all the counters
    Ptr<Packet> packet = item->GetPacket(); 
    TcpHeader tcpHeader;
    packet->PeekHeader(tcpHeader);
    
    // Check if a data packet or ACK packet
    if ((tcpHeader.GetAckNumber()).GetValue() == 1) { 
    	// 1. Extract the App IDs
    	std::vector<uint16_t> app_ids = tcpHeader.GetAppId();

    	// 2. Increment the relevant counters
    	for (int iy = 0; iy<app_ids.size(); iy++) {
    	    auto it_exists = numcc_appid_counters.find(app_ids[iy]);
    	    if (it_exists != numcc_appid_counters.end()) {
    	    	numcc_appid_counters[app_ids[iy]]++;
    	    }
    	    else {
    	    	numcc_appid_counters[app_ids[iy]] = 1;
    	    }
    	}
    
    
    //packet->EnablePrinting();
    //std::cout<<"This is how the packet looks like ::::::::::::::::::: \n";
    //std::cout<<"\n";
    //std::cout << packet->ToString() << std::endl;
    	std::cout<<"This is how the TCP header looks like on ENQUE ::::::::::::::::::: \n";
    	std::cout<<"Seq number : "<<tcpHeader.GetSequenceNumber()<<" AppIds : "<<tcpHeader.GetAppId()[0]<<" Prices: "<< tcpHeader.GetPrices()[0]<<" \n";
    	std::cout << packet->ToString() << std::endl;
    	std::cout<<"Done printing\n";
    }
    // Anos - Peek headers one by one until you find the appropriate header


    // If Queue::Enqueue fails, QueueDisc::DropBeforeEnqueue is called by the
    // internal queue because QueueDisc::AddInternalQueue sets the trace callback

    NS_LOG_LOGIC("Number packets " << GetInternalQueue(0)->GetNPackets());
    NS_LOG_LOGIC("Number bytes " << GetInternalQueue(0)->GetNBytes());

    return retval;
}

Ptr<QueueDiscItem>
NumccQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);

    Ptr<QueueDiscItem> item = GetInternalQueue(0)->Dequeue();

    if (!item)
    {
        NS_LOG_LOGIC("Queue empty");
        return nullptr;
    }

    // 0. Extract the headers, the appids, the prices and update all the counters
    Ptr<Packet> packet = item->GetPacket(); 
    TcpHeader tcpHeader;
    packet->PeekHeader(tcpHeader);

    // Check if a data packet or ACK packet
    if ((tcpHeader.GetAckNumber()).GetValue() == 1) { 
    	packet->RemoveHeader(tcpHeader);

    	// 1. Extract the App IDs
    	std::vector<uint16_t> app_ids = tcpHeader.GetAppId();
    	std::vector<uint16_t> app_prices = tcpHeader.GetPrices();

	// 2. Check if other flows present?
	bool anyone_else = false;
 	for (int iy = 0; iy<app_ids.size()-1; iy++) {
		// TODO - Generalize to heirarchy
		if (numcc_appid_counters[app_ids[iy+1]] - numcc_appid_counters[app_ids[iy]] != 0) {
			anyone_else = true;
			break;
		}
			
	}

    	// 2. Update the prices // TODO check whether to decrement counters first or not
    	for (int iy = 0; iy<app_ids.size(); iy++) {
	    if (true) {
    	    	app_prices[iy] = app_prices[iy] + numcc_appid_counters[app_ids[iy]];
	    }
	    else {
    	    	app_prices[iy] = 0;
	    }
    	}
    	tcpHeader.SetPrices(app_prices);

    	// 3. Decrement the counters
    	for (int iy = 0; iy<app_ids.size(); iy++) {
    	    numcc_appid_counters[app_ids[iy]] = numcc_appid_counters[app_ids[iy]] - 1;
    	}

    	// 4. Add back the modified header
    	const TcpHeader outgoingTcpHeader = tcpHeader;
    	packet->AddHeader(outgoingTcpHeader);
    
    	TcpHeader testHeader;
    	packet->PeekHeader(testHeader);
    	std::cout<<"This is how the TCP header looks like on DEQUE ::::::::::::::::::: \n";
    	std::cout<<"Seq number : "<<testHeader.GetSequenceNumber()<<" AppIds : "<<testHeader.GetAppId()[0]<<" Prices : "<< testHeader.GetPrices()[0]<<" \n";
    	std::cout << packet->ToString() << std::endl;
    	std::cout<<"Done printing\n";
   
    	std::cout<<"Exiting Deque\n";
    }
    return item;
}

Ptr<const QueueDiscItem>
NumccQueueDisc::DoPeek()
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
NumccQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("NumccQueueDisc cannot have classes");
        return false;
    }

    if (GetNPacketFilters() > 0)
    {
        NS_LOG_ERROR("NumccQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        // add a DropTail queue
        AddInternalQueue(
            CreateObjectWithAttributes<DropTailQueue<QueueDiscItem>>("MaxSize",
                                                                     QueueSizeValue(GetMaxSize())));
    }

    if (GetNInternalQueues() != 1)
    {
        NS_LOG_ERROR("NumccQueueDisc needs 1 internal queue");
        return false;
    }

    return true;
}

void
NumccQueueDisc::InitializeParams()
{
    NS_LOG_FUNCTION(this);
}

} // namespace ns3
