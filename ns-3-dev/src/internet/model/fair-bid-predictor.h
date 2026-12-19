/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef FAIR_BID_PREDICTOR_H
#define FAIR_BID_PREDICTOR_H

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
 * Bidding policy for minimum-bandwidth flows (flowtype 0). PopulateTables()
 * loads fair_bid_strategy_<slo>.csv (achieved link share x in [0,1] -> bid);
 * GetBestBid() maps the flow's EWMA link share (TcpSocketState::m_bw) to the bid
 * of the first table entry >= x, so under-served flows bid higher.
 *
 */


class FairBidPredictor : public Object 
{
  public:
     static TypeId GetTypeId(void);
     //std::vector<double> m_fct_bidtable; 

     //std::vector<uint32_t> m_max_bid;	//!< For observing the max bids encountered so far
   
     double m_U{1000};
     bool m_pred_en{false};

    FairBidPredictor();
    ~FairBidPredictor();

    std::vector<double> m_fftable;
    std::vector<double> m_bidtable;
    double w{844};
    double epsilon{1.0};
    double GetBestBid(double sn_N, double alpha);
    void PopulateTables(std::string filePath2);
    //void RegisterBid(uint16_t bid);
    //void GetRawBidData(Ptr<OutputStreamWrapper> stream);
    //void PopulateTables(int s);
};


} // namespace ns3

#endif /* FAIR_BID_PREDICTOR_H */
