/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * SrptBidPredictor: bidding policy for latency-sensitive (SRPT-like) flows (flowtype 1).
 * PopulateTables() loads srpt_bid_strategy_<slo>.csv mapping remaining flow size in 10
 * us slots (0..499) to a bid; GetBestBid() is a direct lookup, so a shrinking flow bids
 * more as it approaches completion, approximating shortest-remaining-processing-time-
 * first.
 */

#include "srpt-bid-predictor.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("SrptBidPredictor");

NS_OBJECT_ENSURE_REGISTERED(SrptBidPredictor);

TypeId
SrptBidPredictor::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::SrptBidPredictor")
	    .SetParent<Object>()
            .SetGroupName("BidPredictor")
            .AddConstructor<SrptBidPredictor>()
            .AddAttribute("UseSRPTPred",
                          "Enable for RL bidding, else fixed policy used",
                          BooleanValue(false),
                          MakeUintegerAccessor(&SrptBidPredictor::m_pred_en),
                          MakeBooleanChecker());
    return tid;
}

	  

SrptBidPredictor::SrptBidPredictor() 
{
	for (uint32_t i = 0; i < 501; i++)
	{
		m_fct_bidtable.push_back(0);
	}
}


SrptBidPredictor::~SrptBidPredictor() 
{

}

void 
SrptBidPredictor::PopulateTables(std::string filePath2) 
{
	// Input the Strategy table
       NS_LOG_INFO("Loading srpt_bid_strategy table");

       std::ifstream file2 (filePath2.c_str ());
       if (!file2.is_open ())
       {
           NS_FATAL_ERROR ("Could not open SRPT Bid-Table file: " << filePath2);
       }
       std::string line2;
       uint32_t fct;
       uint32_t bid;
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


           // Read the fct
           if (std::getline(ss2, token2, ','))
           {
               fct = static_cast<uint32_t>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-table file: " << line2);
           }

           // Read the bid
           if (std::getline(ss2, token2, ','))
           {
               bid = static_cast<double>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-table file: " << line2);
           }


           m_fct_bidtable[fct] = bid;

       }

       file2.close ();

}


double 
SrptBidPredictor::GetBestBid(uint32_t fs_N)
{

	if (fs_N > 499)
		return m_fct_bidtable[499];
	//if (fs_N < 2)
	//	return 1000;
	if (!m_pred_en)
	{
		return m_fct_bidtable[fs_N];
		
	}
	else
	{
	
	}
}




} // namespace ns3
