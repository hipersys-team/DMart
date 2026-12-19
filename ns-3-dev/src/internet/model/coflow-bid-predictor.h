/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef COFLOW_BID_PREDICTOR_H
#define COFLOW_BID_PREDICTOR_H

#include "ns3/queue-disc.h"
#include "tcp-header.h"
#include <vector>
#include <string>       // For std::string
#include <fstream>
#include "ns3/object.h" 
#include "ns3/trace-helper.h"
#include "ns3/edf-bid-predictor.h"
#include "ns3/srpt-bid-predictor.h"

namespace ns3
{

/**
 * @ingroup traffic-control
 *
 * Shared (per-application) bidder for coflows (flowtype 3). The application
 * registers each flow with AddFlow(); the predictor tracks the bottleneck port
 * (largest sum of flow sizes at any src or dst) and derives per-flow bids from
 * the SRPT table (Mode 0, SEBF) or the SRPT/EDF tables (Mode 1, Varys-like).
 * m_cflowsrpt_bidder / m_cflowedf_bidder must be injected by the simulation.
 *
 */


class CoflowBidPredictor : public Object 
{
  public:
     static TypeId GetTypeId(void);
     uint32_t btlnk_loc{0};		// 0 for src and 1 for dst
     std::vector<uint32_t> src_lst;
     std::vector<uint32_t> dst_lst;
     std::vector<std::vector<uint32_t>> src_fs;
     std::vector<std::vector<uint32_t>> dst_fs;
     std::vector<std::vector<uint16_t>> src_fids;
     std::vector<std::vector<uint16_t>> dst_fids;
     std::vector<uint16_t> btlnk_fids;
     double curr_time{0};
     double prev_time{0};
     uint32_t btlnk_index;
     uint32_t btlnk_fct;
     uint32_t m_mode;
     std::vector<uint32_t> fl_size;
     std::vector<uint16_t> fl_ids;
     Ptr<EdfBidPredictor> m_cflowedf_bidder;
     Ptr<SrptBidPredictor> m_cflowsrpt_bidder;



    CoflowBidPredictor();
    ~CoflowBidPredictor();


    uint32_t IsBottleneck(uint32_t fs, uint16_t fid, uint32_t src, uint32_t dst);
    void ComputeBottleneck();
    void AddFlow(uint32_t fs, uint16_t fid, uint32_t src, uint32_t dst);
    void SortFlowsBySizeDesc();
    double GetBestBid(uint32_t fs, uint16_t fid, uint32_t src, uint32_t dst);
    uint32_t GetBtlnkFs();
};


} // namespace ns3

#endif /* COFLOW_BID_PREDICTOR_H */
