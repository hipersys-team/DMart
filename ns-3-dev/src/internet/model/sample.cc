/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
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
            .AddConstructor<CoflowBidPredictor>(),
            .AddAttribute("Mode",
                          "SEBF or Varys",
                          UintegerValue(1),
                          MakeUintegerAccessor(&TcpSocketBase::m_mode),
                          MakeUintegerChecker<uint16_t>());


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
CoflowBidPredictor::AddFlow(double fs, uint16_t fid, uint32_t src, uint32_t dst)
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
		src_fs.push_back(std::vector<double>(1,fs));	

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
		dst_fs.push_back(std::vector<double>(1,fs));	
	}

}

void
CoflowBidPredictor::ComputeBottleneck()
{

	// Compute the bottleneck flow
	std::cout<<"Inside ComputeBtlnk of Coflow Bidder \n"; 
	double bsize = 0;
	double bsize_prev = 0;
	uint32_t bindex = 0;
	for(uint32_t i=0; i < src_lst.size(); i++)
	{
		bsize = std::max<double>(bsize, std::accumulate(src_fs[i].begin(), src_fs[i].end(), 0));
		if (bsize > bsize_prev)
			bindex = i;
		bsize_prev = bsize;

	}

	double csize = 0;
	double csize_prev = 0;
	uint32_t cindex = 0;
	for(uint32_t i=0; i < dst_lst.size(); i++)
	{
		csize = std::max<double>(csize, std::accumulate(dst_fs[i].begin(), dst_fs[i].end(), 0));
		if (csize > csize_prev)
			cindex = i;
		csize_prev = csize;

	}

	btlnk_fids.clear();
	std::cout <<" Src bsize : " << bsize << " Dst csize : " << csize << " \n";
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
			std::cout<<" Index : " << indices[k] << " src Botlleneck fid : " << btlnk_fids[k] << "\n";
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
			std::cout<<" Index : " << indices[k] << " dst Botlleneck fid : " << btlnk_fids[k] << "\n";
		}
	}
	std::cout<<"Coflow btlnk_loc : " << btlnk_loc << " Size : " << btlnk_fct << " Index : " << btlnk_index << " \n"; 

}


uint32_t
CoflowBidPredictor::IsBottleneck(double fs, uint16_t fid, uint32_t src, uint32_t dst)
{
	double bmax = 0;
	double cmax = 0;
	int sindex = 0;
	int dindex = 0;
	double src_bt = 0;
	double dst_bt = 0;
	double main_bt = 0;
	int ind1 = 0;
	int ind2 = 0;
	int ind = 0;
	auto it = std::find(src_lst.begin(), src_lst.end(), src);
	if (it != src_lst.end()) {
		sindex = std::distance(src_lst.begin(), it);
		auto ia = std::find(src_fids[sindex].begin(), src_fids[sindex].end(), fid);
		ind1 = std::distance(src_fids[sindex].begin(), ia);
		src_fs[sindex][ind] = fs;
		src_bt =std::accumulate(src_fs[sindex].begin(), src_fs[sindex].end(), 0);
 
		//std::cout<<"Updating flowsize params here for src : " << sindex << " " << ind << " " << src_fs[sindex][ind] << "\n";
	}

	auto itt = std::find(dst_lst.begin(), dst_lst.end(), dst);
	if (itt != dst_lst.end()) {
		dindex = std::distance(dst_lst.begin(), itt);
		auto ia = std::find(dst_fids[dindex].begin(), dst_fids[dindex].end(), fid);
		ind2 = std::distance(dst_fids[dindex].begin(), ia);
		dst_fs[dindex][ind] = fs;
		dst_bt =std::accumulate(dst_fs[sindex].begin(), dst_fs[sindex].end(), 0);
		//std::cout<<"Updating flowsize params here for dst : " << dindex << " " << ind << " " << dst_fs[dindex][ind] << "\n";

	}
	main_bt = std::max<double>(src_bt, dst_bt);
	if (src_bt > dst_bt)
	{
		ind  = ind1;
	}
	else
	{
		ind  = ind2
	}	
	curr_time = (Simulator::Now()).GetSeconds();
	if (curr_time - prev_time > 0.00002)
	{
		ComputeBottleneck();
		prev_time = curr_time;
	}
	
	auto ity = std::find(btlnk_fids.begin(), btlnk_fids.end(), fid);
	if (ity != btlnk_fids.end()) {
		uint32_t in  = 	std::distance(btlnk_fids.begin(), ity);
		// Here add logic
		return (in+1);
	}
	else if (max_bt > btlnk_fct - 8)
	{
		// Check TODO : Portgas D. Ace
		return (btlnk_fids.size() + ind + 1);
	}
	else
	{ 
		return 0;

	}



	
}

double
CoflowBidPredictor::GetCoflowSlack()
{

	return btlnk_fct;
	
}

double
CoflowBidPredictor::GetBtlnkFs()
{
	
	ComputeBottleneck();
	return btlnk_fct;
	
}




} // namespace ns3

