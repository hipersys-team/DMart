/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

/**
 * TcpMarket: the DMart sender. Derives from TcpLinuxReno but replaces window control
 * with auction feedback: before data is sent a zero-length PROBE carrying the flow's bid
 * is issued (TcpSocketBase::SendProbePacket); the probe ACK echoes WIN/LOSE, the path
 * price and the hop where the flow lost. On WIN (or in PifoQueue mode) cwnd is opened to
 * 10*MSS*hops, on LOSE it is held at 2*MSS. The bid is recomputed on every ACK by one of
 * the pluggable predictors selected by TcpSocketState::m_flowtype (0 fair-share, 1 SRPT,
 * 2 deadline/EDF, 3 coflow, 4 constant). Payments accumulate as acked_segments x last
 * echoed price.
 */

#include "tcp-market.h"
#include "tcp-socket-state.h"
#include "edf-bid-predictor.h"

#include "ns3/log.h"
#include "ns3/simulator.h"
#include "ns3/boolean.h"
#include <algorithm>
#include <math.h>
#include <algorithm>
#include <vector>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpMarket");
NS_OBJECT_ENSURE_REGISTERED(TcpMarket);

TypeId
TcpMarket::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpMarket")
                            .SetParent<TcpLinuxReno>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpMarket>()
                            .AddAttribute("PifoQueue",
                                          "If true, do not gate send/cwnd on auction WIN (PIFO leftovers)",
                                          BooleanValue(false),
                                          MakeBooleanAccessor(&TcpCongestionOps::m_pifoQueue),
                                          MakeBooleanChecker())
            		    .AddTraceSource("TargetRate",
            		                    "Current target rate Value",
            		                    MakeTraceSourceAccessor(&TcpMarket::m_traceTar),
            		                    "ns3::TcpMarket::TarTracedCallback");

    return tid;
}


std::string
TcpMarket::GetName() const
{
    return "TcpMarket";
}


TcpMarket::TcpMarket()
    : TcpLinuxReno(),
      m_ackedBytesTotal(0),
      m_target(0)
{
    NS_LOG_FUNCTION(this);
}

TcpMarket::TcpMarket(const TcpMarket& sock)
    : TcpLinuxReno(sock),
      m_ackedBytesTotal(sock.m_ackedBytesTotal),
      m_lot(sock.m_lot)

{
    NS_LOG_FUNCTION(this);
}



TcpMarket::~TcpMarket()
{
}

Ptr<TcpCongestionOps>
TcpMarket::Fork()
{
    return CopyObject<TcpMarket>(this);
}


void
TcpMarket::Init(Ptr<TcpSocketState> tcb)
{
    NS_LOG_FUNCTION(this << tcb);
    //tcb->m_curr_bid = static_cast<uint32_t>(2048 - tcb->m_flowsize*2048/m_lot);
    auto it = std::upper_bound(tcb->m_utilityMetric.begin(), tcb->m_utilityMetric.end(), static_cast<double>(tcb->m_flowsize));
    if (it != tcb->m_utilityMetric.end()) {
    	int index = std::distance(tcb->m_utilityMetric.begin(), it);
    	tcb->m_curr_bid = tcb->m_flowUtility[index];	
    }
    else 
            tcb->m_curr_bid = 1;
    
    prev_tstamp = Simulator::Now().GetMicroSeconds();
    prev_time = 0;
    curr_time = 0;

}


void
TcpMarket::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);
    m_ackedBytesTotal += segmentsAcked * tcb->m_segmentSize; 
    tcb->m_tot_payment += segmentsAcked*tcb->m_rcvd_bid;

    // Bandwidth EWMA moved to the 10us TcpLinuxReno::BwUpdate timer so
    // HOL-blocked flows (no ACKs) still decay; only accumulate bytes here.
    win_ackbytes += segmentsAcked * tcb->m_segmentSize;


    uint64_t remaining_size=0;
    double est_FCT = 0;
    double remaining_time = 0;
    int64_t curr_tstamp = Simulator::Now().GetMicroSeconds();


    double new_deadline = tcb->m_deadline - (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0;
    if (new_deadline < 0)
	new_deadline = 0;

    double rt = static_cast<double>(tcb->m_remain_flowsize*8.0/tcb->m_linkRate);
    uint32_t fsn = static_cast<uint32_t>(std::max<double>(1, rt/10));
    uint32_t dln = static_cast<uint32_t>(std::max<double>(1, new_deadline/10));
    uint32_t chn = static_cast<uint32_t>(tcb->m_tot_payment/410000);
    double mybid = 1;


    est_FCT = (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0 + rt;
    tcb->m_flowFCT = est_FCT;
    
    switch(tcb->m_flowtype)
    {
    case 0:
        mybid = (tcb->m_fair_bidder)->GetBestBid(tcb->m_bw, tcb->m_alpha);
        break;
    
    case 1:
        mybid = (tcb->m_srpt_bidder)->GetBestBid(fsn);
    
        break;
    
    case 2:
        mybid = (tcb->m_edf_bidder)->GetBestBid(fsn, dln, chn);
        break;
    
    case 3:
        mybid = (tcb->m_cflow_bidder)->GetBestBid(fsn, tcb->m_flowID, tcb->m_tsrc, tcb->m_tdst);
        break;

    case 4:
	mybid = 1;
	break;
    
    default:
        mybid = (tcb->m_srpt_bidder)->GetBestBid(fsn);
        break;

    }
    // Bids are unsigned on the wire; never let a negative/zero DP output wrap.
    tcb->m_curr_bid = static_cast<uint32_t>(std::max(1.0, mybid));


    //tcb->m_ccauction_flag = 1;
    m_target = tcb->m_curr_bid;
    m_traceTar(m_target);

}



void
TcpMarket::CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    
    if (m_suppressIncreaseIfCwndLimited && !tcb->m_isCwndLimited)
    {
        NS_LOG_DEBUG("No increase because current cwnd " << tcb->m_cWnd
                                                         << " is not limiting the flow");
        return;
    }

    uint32_t w = tcb->m_cWnd / tcb->m_segmentSize;

    // Floor w to 1 if w == 0
    if (w == 0)
    {
        w = 1;
    }

    if (m_cWndCnt >= w)
    {
        tcb->m_cWnd += tcb->m_segmentSize;
        NS_LOG_DEBUG("Adding 1 segment to m_cWnd");

    }
    m_cWndCnt += segmentsAcked;
    NS_LOG_DEBUG("Adding 1 segment to m_cWndCnt");

    if (m_cWndCnt >= w)
    {
        uint32_t delta = m_cWndCnt / w;

        m_cWndCnt -= delta * w;
        tcb->m_cWnd += delta * tcb->m_segmentSize;

        NS_LOG_DEBUG("Subtracting delta * w from m_cWndCnt " << delta * w);
    }

    tcb->m_cWnd = std::max<uint32_t>(tcb->m_cWnd, 2*tcb->m_segmentSize);
    NS_LOG_DEBUG("At end of CongestionAvoidance(), m_cWnd: " << tcb->m_cWnd
                                                             << " m_cWndCnt: " << m_cWndCnt);
}

void
TcpMarket::IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    // Linux tcp_in_slow_start() condition
    if (m_pifoQueue || (tcb->m_rcvd_auction_status == 1)) {	// If it wins auction..... 	
    //if (tcb->m_cWnd < tcb->m_ssThresh)
    //{
    //    NS_LOG_DEBUG("In slow start, m_cWnd " << tcb->m_cWnd << " m_ssThresh " << tcb->m_ssThresh);
    //    segmentsAcked = SlowStart(tcb, segmentsAcked);
    //}
    if (tcb->m_cWnd <  10*tcb->m_segmentSize*tcb->m_num_hops) {
        tcb->m_cWnd =  10*tcb->m_segmentSize*tcb->m_num_hops;
    }
    else
    {
        NS_LOG_DEBUG("In cong. avoidance, m_cWnd " << tcb->m_cWnd << " m_ssThresh "
                                                   << tcb->m_ssThresh);
    	//CongestionAvoidance(tcb, segmentsAcked);
    }
    }
    else {					// If it loses auction, then cannot send
    	tcb->m_cWnd = 2*tcb->m_segmentSize; 
    }
}



uint32_t
TcpMarket::GetSsThresh(Ptr<const TcpSocketState> state, uint32_t bytesInFlight)
{
    NS_LOG_FUNCTION(this << state << bytesInFlight);

    // In Linux, it is written as:  return max(tp->snd_cwnd >> 1U, 2U);
    return std::max<uint32_t>(2 * state->m_segmentSize, state->m_cWnd / 2);
}

}
