/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * BidRegistrar: per-node trace sink for observed auction prices. Aggregated on a Node
 * and looked up by TcpSocketBase; when registration is enabled for a flow every probe
 * ACK / SYN-ACK records (flowid, echoed price) and GetRawBidData() dumps the list to
 * results/AITraces/maxbid-*.dat, which scripts/plot_bid.py turns into the global price
 * CDF (ewma_bid_cdf.txt) used to fit bidding policies. It does not influence bidding.
 */

#include "bid-registrar.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"
#include <cmath>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("BidRegistrar");

NS_OBJECT_ENSURE_REGISTERED(BidRegistrar);

TypeId
BidRegistrar::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::BidRegistrar")
	    .SetParent<Object>()
            .SetGroupName("BidPredictor")
            .AddConstructor<BidRegistrar>();

    return tid;
}

	  

BidRegistrar::BidRegistrar() 
{

}

BidRegistrar::~BidRegistrar() 
{

}

void 
BidRegistrar::RegisterBid(uint16_t fid, uint16_t bid)
{
	m_max_bid.push_back(bid);
	m_that_flow.push_back(fid);
}

void
BidRegistrar::GetRawBidData(Ptr<OutputStreamWrapper> stream)
{
	for (uint32_t i =0 ; i < m_max_bid.size(); i++)
	{
		*stream->GetStream() << "FID : " << m_that_flow[i] << " MAXBID: " << m_max_bid[i] << std::endl;
	}	
}

} // namespace ns3
