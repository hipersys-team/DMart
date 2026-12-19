/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef BID_REGISTRAR_H
#define BID_REGISTRAR_H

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
 * Per-node trace sink for observed auction prices. Aggregated on a Node and
 * looked up by TcpSocketBase; RegisterBid() records (flow id, echoed price) and
 * GetRawBidData() dumps the list for offline fitting of bidding policies. It
 * does not influence bidding.
 *
 */


class BidRegistrar : public Object 
{
  public:
     static TypeId GetTypeId(void);

     std::vector<uint32_t> m_max_bid;	//!< For observing the max bids encountered so far
     std::vector<uint32_t> m_that_flow;	//!< Flow id associated with each recorded bid

    BidRegistrar();
    ~BidRegistrar();


    void RegisterBid(uint16_t fid, uint16_t bid);
    void GetRawBidData(Ptr<OutputStreamWrapper> stream);
};


} // namespace ns3

#endif /* BID_REGISTRAR_H */
