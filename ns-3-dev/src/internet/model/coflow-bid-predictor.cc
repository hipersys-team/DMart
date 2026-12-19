/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * CoflowBidPredictor: shared (per-application) bidder for coflows (flowtype 3). The
 * application registers every flow with AddFlow(size, fid, src, dst); the predictor
 * recomputes the bottleneck port (largest sum of flow sizes at any src or dst) at most
 * every 10 us. Mode 0 (SEBF) bids the SRPT bid for the bottleneck size minus the flow's
 * rank in the size-sorted coflow; Mode 1 (Varys-like) does the same for bottleneck flows
 * and uses the EDF table with deadline = bottleneck completion time for the others.
 * Requires m_cflowsrpt_bidder / m_cflowedf_bidder to be injected by the simulation
 * script.
 */

#include "coflow-bid-predictor.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/nstime.h"
#include "ns3/core-module.h"
#include <cmath>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("CoflowBidPredictor");

NS_OBJECT_ENSURE_REGISTERED(CoflowBidPredictor);

TypeId
CoflowBidPredictor::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::CoflowBidPredictor")
	    .SetParent<Object>()
            .SetGroupName("BidPredictor")
            .AddConstructor<CoflowBidPredictor>()
            .AddAttribute("Mode",
                          "Set the mode, 0:SEBF, 1:Varys",
                          UintegerValue(0),
                          MakeUintegerAccessor(&CoflowBidPredictor::m_mode),
                          MakeUintegerChecker<uint32_t>());

    return tid;
}

  

CoflowBidPredictor::CoflowBidPredictor() 
{
	curr_time = (Simulator::Now()).GetSeconds();
	prev_time = (Simulator::Now()).GetSeconds();
}


CoflowBidPredictor::~CoflowBidPredictor() 
{

}

void
CoflowBidPredictor::AddFlow(uint32_t fs, uint16_t fid, uint32_t src, uint32_t dst)
{
	auto it = std::find(src_lst.begin(), src_lst.end(), src);
	
	if (it != src_lst.end()) {
		int index = std::distance(src_lst.begin(), it);
		src_fids[index].push_back(fid);
		src_fs[index].push_back(fs);
	}
	else {
		src_lst.push_back(src);
		src_fids.push_back(std::vector<uint16_t>(1,fid));
		src_fs.push_back(std::vector<uint32_t>(1,fs));	

	}

	auto itt = std::find(dst_lst.begin(), dst_lst.end(), dst);
	if (itt != dst_lst.end()) {
		int index = std::distance(dst_lst.begin(), itt);
		dst_fids[index].push_back(fid);
		dst_fs[index].push_back(fs);
	}
	else {
		dst_lst.push_back(dst);
		dst_fids.push_back(std::vector<uint16_t>(1,fid));
		dst_fs.push_back(std::vector<uint32_t>(1,fs));	
	}

	fl_size.push_back(fs);
	fl_ids.push_back(fid);

}


void
CoflowBidPredictor::SortFlowsBySizeDesc()
{

    size_t n = fl_ids.size();

    // Create indices 0, 1, 2, ..., n-1
    std::vector<size_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0);

    // Sort indices based on flow size, descending
    std::sort(idx.begin(), idx.end(),
              [&](size_t i, size_t j) {
                  return fl_size[i] > fl_size[j];
              });

    // Reorder both vectors
    std::vector<uint16_t> sorted_ids(n);
    std::vector<uint32_t> sorted_size(n);

    for (size_t k = 0; k < n; ++k) {
        sorted_ids[k] = fl_ids[idx[k]];
        sorted_size[k] = fl_size[idx[k]];
    }

    fl_ids = std::move(sorted_ids);
    fl_size = std::move(sorted_size);
}	

void
CoflowBidPredictor::ComputeBottleneck()
{
	
	// Arrange the flows in the order of their sizes
	SortFlowsBySizeDesc();
	
	// Compute the bottleneck flow
	NS_LOG_DEBUG("Inside ComputeBtlnk of Coflow Bidder");
	uint32_t bsize = 0;
	uint32_t bsize_prev = 0;
	uint32_t bindex = 0;
	for(uint32_t i=0; i < src_lst.size(); i++)
	{
		bsize = std::max<uint32_t>(bsize, std::accumulate(src_fs[i].begin(), src_fs[i].end(), 0));
		if (bsize > bsize_prev)
			bindex = i;
		bsize_prev = bsize;

	}

	uint32_t csize = 0;
	uint32_t csize_prev = 0;
	uint32_t cindex = 0;
	for(uint32_t i=0; i < dst_lst.size(); i++)
	{
		csize = std::max<uint32_t>(csize, std::accumulate(dst_fs[i].begin(), dst_fs[i].end(), 0));
		if (csize > csize_prev)
			cindex = i;
		csize_prev = csize;

	}

	btlnk_fids.clear();
	NS_LOG_DEBUG(" Src bsize : " << bsize << " Dst csize : " << csize);
	if (bsize > csize)
	{
		btlnk_loc = 0;
		btlnk_fct = bsize;
		btlnk_index = bindex;

    		// 1. Create a vector of indices
		auto& row = src_fs[bindex];
    		std::vector<uint32_t> indices(src_fs[bindex].size());
    		std::iota(indices.begin(), indices.end(), 0);
    		std::sort(indices.begin(), indices.end(),
              		[&row](uint32_t a, uint32_t b) {
                  	return row[a] < row[b];
              	});
		for (uint32_t k = 0; k < src_fs[bindex].size(); k++)
		{
			btlnk_fids.push_back(src_fids[bindex][indices[k]]);
			//std::cout<<" Actual src flowsize : " << src_fs[bindex][k] << " Flow : " << src_fids[bindex][k] << "\n";
			NS_LOG_DEBUG(" Index : " << indices[k] << " src Botlleneck fid : " << btlnk_fids[k]);
		}
	}
	else
	{
		btlnk_loc = 1;
		btlnk_fct = csize;
		btlnk_index = cindex;

    		// 1. Create a vector of indices
		auto& row = src_fs[bindex];
    		std::vector<uint32_t> indices(dst_fs[cindex].size());
    		std::iota(indices.begin(), indices.end(), 0);
    		std::sort(indices.begin(), indices.end(),
              		[&row](uint32_t a, uint32_t b) {
                  	return row[a] < row[b];
              	});
		for (uint32_t k = 0; k < dst_fs[cindex].size(); k++)
		{
			btlnk_fids.push_back(dst_fids[cindex][indices[k]]);
			//std::cout<<" Actual dst flowsize : " << dst_fs[cindex][k] << " Flow : " << dst_fids[cindex][k] << "\n";
			NS_LOG_DEBUG(" Index : " << indices[k] << " dst Botlleneck fid : " << btlnk_fids[k]);
		}
	}
	NS_LOG_DEBUG("Coflow btlnk_loc : " << btlnk_loc << " Size : " << btlnk_fct << " Index : " << btlnk_index);

}


double
CoflowBidPredictor::GetBestBid(uint32_t fs, uint16_t fid, uint32_t src, uint32_t dst)
{
	// 1. Find whether the flow lies on a bottleneck and the botlleneck size
	uint32_t bmax = 0;
	uint32_t cmax = 0;
	int sindex = 0;
	int dindex = 0;
	auto it = std::find(src_lst.begin(), src_lst.end(), src);
	int sind = 0, dind = 0;
	uint32_t srci, dsti;
	if (it != src_lst.end()) {
		sindex = std::distance(src_lst.begin(), it);
		auto ia = std::find(src_fids[sindex].begin(), src_fids[sindex].end(), fid);
		sind = std::distance(src_fids[sindex].begin(), ia);
		src_fs[sindex][sind] = fs;
		//std::cout<<"Updating flowsize params here for src : " << sindex << " " << ind << " " << src_fs[sindex][ind] << "\n";
	}
	srci = std::accumulate(src_fs[sindex].begin(), src_fs[sindex].end(), 0);

	auto itt = std::find(dst_lst.begin(), dst_lst.end(), dst);
	if (itt != dst_lst.end()) {
		dindex = std::distance(dst_lst.begin(), itt);
		auto ia = std::find(dst_fids[dindex].begin(), dst_fids[dindex].end(), fid);
		dind = std::distance(dst_fids[dindex].begin(), ia);
		dst_fs[dindex][dind] = fs;
		//std::cout<<"Updating flowsize params here for dst : " << dindex << " " << ind << " " << dst_fs[dindex][ind] << "\n";

	}
	dsti = std::accumulate(dst_fs[dindex].begin(), dst_fs[dindex].end(), 0);

	uint32_t dis = std::max<uint32_t>(srci, dsti);
	curr_time = (Simulator::Now()).GetSeconds();
	if (curr_time - prev_time > 0.00001)
	{
		ComputeBottleneck();
		prev_time = curr_time;
	}
	
	auto ity = std::find(btlnk_fids.begin(), btlnk_fids.end(), fid);
	double bid = 1;
	double mybid = 1;
	int indii = 0;
	// Find the net data shared by this flow with others
        uint32_t fs_bt = std::max<uint32_t>(srci, dsti);

	if (srci > dsti)
	{
		indii = sind;	
	}
	else
	{
		indii = dind;
	}

	bid = m_cflowsrpt_bidder->GetBestBid(btlnk_fct);
	NS_LOG_DEBUG("Exercising cflow SRPT bidder for fs : " << btlnk_fct << " Bid : " << bid);
	if (m_mode == 0) {
		// Just the smallest effective btlnk first
		auto it = std::find(fl_ids.begin(), fl_ids.end(), fid);
		uint32_t ind = (it != fl_ids.end()) ? (it - fl_ids.begin()) : 0; 
		mybid = bid - static_cast<double>(ind);
		//if (ity != btlnk_fids.end()) {
		//	uint32_t in  = 	std::distance(btlnk_fids.begin(), ity);
		//	mybid = bid - in;
		//	std::cout<<"Bottleneck flow : " << fs << "\n";
		//}
	}
	else {
		// Varys
		if (ity != btlnk_fids.end()) {
			uint32_t in  = 	std::distance(btlnk_fids.begin(), ity);
			mybid = bid - static_cast<double>(in);
			NS_LOG_DEBUG("Bottleneck flow : " << fs);
		}
		//else if (dis > btlnk_fct - 5)
		//{ 
		//	mybid = bid - 1;
		//}
		else
		{
			NS_LOG_DEBUG("Normal flow with EDF");
			mybid = m_cflowedf_bidder->GetBestBid(fs_bt - indii , btlnk_fct+1, 0);
		}

	}

	// Bids are unsigned on the wire; keep the minimum bid at 1.
	if (mybid < 1.0)
		mybid = 1.0;
	return mybid;


	
}


uint32_t
CoflowBidPredictor::GetBtlnkFs()
{
	
	ComputeBottleneck();
	return btlnk_fct;
	
}




} // namespace ns3
