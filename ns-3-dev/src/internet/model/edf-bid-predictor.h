/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef EDF_BID_PREDICTOR_H
#define EDF_BID_PREDICTOR_H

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
 * Table-driven bidding policy for deadline flows (flowtype 2). PopulateTables()
 * loads dl_bid_strategy_<slo>.csv, a 201x201 table indexed by [remaining size in
 * 10 us slots][slack = deadline slots - size slots]; GetBestBid() returns that
 * entry, clamping oversized flows to the table edge and bidding 1 once the
 * deadline is infeasible.
 *
 */


class EdfBidPredictor : public Object 
{
  public:
     static TypeId GetTypeId(void);
     std::vector<double> m_bid_lst;
     std::vector<double> m_bid_cdf;
     std::vector<double> m_psuccess;
     std::vector<std::vector<double>> m_fct_dl_bidtable; 

     std::vector<uint32_t> m_max_bid;	//!< For observing the max bids encountered so far
     bool isFree{true};
   
     double m_U{1000};
     double m_budget{600};
     bool m_pred_en{false};
     bool m_terminate{false};

    EdfBidPredictor();
    ~EdfBidPredictor();


    double GetBestBid(uint32_t fs_N, uint32_t deadline_N, uint32_t ch_N);
    //void RegisterBid(uint16_t bid);
    //void GetRawBidData(Ptr<OutputStreamWrapper> stream);
    void PopulateTables(std::string filePath2);
};


} // namespace ns3

#endif /* EDF_BID_PREDICTOR_H */
