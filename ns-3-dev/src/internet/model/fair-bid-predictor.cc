/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * FairBidPredictor: bidding policy for minimum-bandwidth flows (flowtype 0).
 * PopulateTables() loads fair_bid_strategy_<slo>.csv (achieved link share x in [0,1] ->
 * bid). GetBestBid() takes the flow's EWMA share of the link (TcpSocketState::m_bw,
 * updated every 10 us by TcpLinuxReno::BwUpdate) and returns the bid for the first table
 * entry >= x, so under-served flows bid higher.
 */

#include "fair-bid-predictor.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"
#include <cmath>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("FairBidPredictor");

NS_OBJECT_ENSURE_REGISTERED(FairBidPredictor);

TypeId
FairBidPredictor::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::FairBidPredictor")
	    .SetParent<Object>()
            .SetGroupName("BidPredictor")
            .AddConstructor<FairBidPredictor>();
    return tid;
}

	  

FairBidPredictor::FairBidPredictor() 
{

}

void
FairBidPredictor::PopulateTables(std::string filePath2) 
{
       std::ifstream file2 (filePath2.c_str ());
       if (!file2.is_open ())
       {
           NS_FATAL_ERROR ("Could not open Bid-Table file: " << filePath2);
       }
       std::string line2;
       double xx;
       double xbid;
      while (std::getline (file2, line2))
       {
           // Skip comment lines and empty lines
           if (line2.empty () || line2[0] == '#')
           {
               continue;
           }

           // Use a stringstream to parse the line
           std::stringstream ss2(line2);
           std::string token2;


           // Read the avg w
           if (std::getline(ss2, token2, ','))
           {
               xx = static_cast<double>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-table file: " << line2);
           }

           // Read the tail w
           if (std::getline(ss2, token2, ','))
           {
               xbid = static_cast<double>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-table file: " << line2);
           }


	m_fftable.push_back(xx);
	m_bidtable.push_back(xbid);
       }
	//w = val_avg;

}


FairBidPredictor::~FairBidPredictor() 
{

}


double 
FairBidPredictor::GetBestBid(double sn_N, double alpha)
{

	//double x = std::min<double>(1.0, std::max<double>(sn_N*(1-alpha) - 0.002, 0.001));
	double x = std::min<double>(1.0, std::max<double>(sn_N, 0.001));
	double bid = 1;
	auto it = std::lower_bound(m_fftable.begin(), m_fftable.end(), x);
	if (it != m_fftable.end())
	{
		size_t index = std::distance(m_fftable.begin(), it);
		bid = m_bidtable[index];
	
	}
	//std::cout<<"Current x : " << x << "\n";
	return bid;

}




} // namespace ns3
