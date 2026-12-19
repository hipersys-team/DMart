/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * EdfBidPredictor: table-driven bidding policy for deadline flows (flowtype 2).
 * PopulateTables() loads dl_bid_strategy_<slo>.csv, a 201x201 table indexed by
 * [remaining size in 10 us slots][slack = deadline slots - size slots] produced by the
 * offline dynamic program in scripts/bid_dp.py. GetBestBid() returns that entry,
 * clamping oversized flows to the last row/column and bidding the minimum (1) when the
 * deadline is already infeasible.
 */

#include "edf-bid-predictor.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"
#include <algorithm>
#include <cmath>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("EdfBidPredictor");

NS_OBJECT_ENSURE_REGISTERED(EdfBidPredictor);

TypeId
EdfBidPredictor::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::EdfBidPredictor")
	    .SetParent<Object>()
            .SetGroupName("BidPredictor")
            .AddConstructor<EdfBidPredictor>()
            .AddAttribute("UsePred",
                          "Enable MC for bidding, otherwise a pre-computed table is used",
                          BooleanValue(false),
                          MakeUintegerAccessor(&EdfBidPredictor::m_pred_en),
                          MakeBooleanChecker());
    return tid;
}

	  

EdfBidPredictor::EdfBidPredictor() 
{
       std::string filePath = "src/internet/model/random_bidcdf.txt";
       std::ifstream file (filePath.c_str ());
       if (!file.is_open ())
       {
           NS_FATAL_ERROR ("Could not open Bid-CDF file: " << filePath);
       }

       std::string line;
       double bid_value;
       double cdf;
       while (std::getline (file, line))
       {
           // Skip comment lines and empty lines
           if (line.empty () || line[0] == '#')
           {
               continue;
           }

           // Use a stringstream to parse the line
           std::stringstream ss(line);
           std::string token;


           // Read the value (Flowsize)
           if (std::getline(ss, token, ','))
           {
               bid_value = std::stod(token);
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-CDF file: " << line);
           }

           // Read the cumulative probability (CDF)
           if (std::getline(ss, token, ','))
           {
               cdf = std::stod(token);
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in CDF file: " << line);
           }

           m_bid_lst.push_back(bid_value);
           m_bid_cdf.push_back(cdf);

       }

       file.close ();



       m_fct_dl_bidtable.resize(201);
       for (uint32_t oi =0; oi < 201; oi++){
           m_fct_dl_bidtable[oi].resize(201, 0);
       }




}


EdfBidPredictor::~EdfBidPredictor() 
{

}

void 
EdfBidPredictor::PopulateTables(std::string filePath2) 
{
       NS_LOG_INFO("Loading dl_bid_strategy table");

       std::ifstream file2 (filePath2.c_str ());
       if (!file2.is_open ())
       {
           NS_FATAL_ERROR ("Could not open Bid-Table file: " << filePath2);
       }
       std::string line2;
       uint32_t fct;
       uint32_t dl;
       double bid;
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

           // Read the dl
           if (std::getline(ss2, token2, ','))
           {
               dl = static_cast<uint32_t>(std::stod(token2));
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


           m_fct_dl_bidtable[fct][dl] = bid;

       }

       file2.close ();



}

double 
EdfBidPredictor::GetBestBid(uint32_t fs_N, uint32_t deadline_N, uint32_t ch_N)
{
	double biid = 1;
	if (fs_N >= deadline_N)
	{
		// Infeasible: cannot finish before the deadline even winning every slot.
		biid = 1;
	}
	else
	{
		// Clamp both indices onto the table instead of falling back to a bid of
		// 1 for oversized flows: a flow larger than the last row is the most
		// urgent thing in the network once its slack is tight, and the fallback
		// silently demoted it to best-effort. The last row/column is the most
		// relaxed entry the DP solved for, so clamping keeps the urgency shape.
		uint32_t slack_N = deadline_N - fs_N;
		uint32_t row = std::min<uint32_t>(fs_N, m_fct_dl_bidtable.size() - 1);
		uint32_t col = std::min<uint32_t>(slack_N, m_fct_dl_bidtable[row].size() - 1);
		biid = m_fct_dl_bidtable[row][col];
	}


	return biid;
		
}




} // namespace ns3
