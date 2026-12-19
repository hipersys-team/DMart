/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef SRPT_BID_PREDICTOR_H
#define SRPT_BID_PREDICTOR_H

#include "ns3/queue-disc.h"
#include "tcp-header.h"
#include <vector>
#include <string>       // For std::string
#include <fstream>
#include "ns3/object.h" 
#include "ns3/trace-helper.h"

namespace ns3
{

/**
 * @ingroup traffic-control
 *
 * Bidding policy for latency-sensitive (SRPT-like) flows (flowtype 1).
 * PopulateTables() loads srpt_bid_strategy_<slo>.csv mapping remaining flow size
 * in 10 us slots (0..499) to a bid; GetBestBid() is a direct lookup, so a flow
 * bids more as it approaches completion.
 *
 */


class SrptBidPredictor : public Object 
{
  public:
     static TypeId GetTypeId(void);
     std::vector<double> m_fct_bidtable; 

     std::vector<uint32_t> m_max_bid;	//!< For observing the max bids encountered so far
   
     double m_U{1000};
     bool m_pred_en{false};

    SrptBidPredictor();
    ~SrptBidPredictor();


    double GetBestBid(uint32_t fs_N);
    //void RegisterBid(uint16_t bid);
    //void GetRawBidData(Ptr<OutputStreamWrapper> stream);
    void PopulateTables(std::string filePath2);



};


} // namespace ns3

#endif /* SRPT_BID_PREDICTOR_H */
