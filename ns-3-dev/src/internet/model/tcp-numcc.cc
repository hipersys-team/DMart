/*
 * Copyright (c) 2025 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

#include "tcp-numcc.h"
#include "tcp-socket-state.h"

#include "ns3/log.h"
#include "ns3/simulator.h"
#include <algorithm>
#include <math.h>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpNumcc");
NS_OBJECT_ENSURE_REGISTERED(TcpNumcc);

TypeId
TcpNumcc::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpNumcc")
                            .SetParent<TcpLinuxReno>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpNumcc>()
            		    .AddAttribute("Link_Capacity",
            		                  "Capacity of the bottleneck link in Mbps",
            		                  UintegerValue(100),
            		                  MakeUintegerAccessor(&TcpNumcc::m_C),
            		                  MakeUintegerChecker<uint32_t>(0, 1000000))
            		    .AddTraceSource("TargetRate",
            		                    "Current target rate Value",
            		                    MakeTraceSourceAccessor(&TcpNumcc::m_traceTar),
            		                    "ns3::TcpNumcc::TarTracedCallback");

    return tid;
}


std::string
TcpNumcc::GetName() const
{
    return "TcpNumcc";
}


TcpNumcc::TcpNumcc()
    : TcpLinuxReno(),
      m_ackedBytesTotal(0),
      m_cur_rate(0),
      m_beta(1)
{
    NS_LOG_FUNCTION(this);
}

TcpNumcc::TcpNumcc(const TcpNumcc& sock)
    : TcpLinuxReno(sock),
      m_ackedBytesTotal(sock.m_ackedBytesTotal),
      m_beta(sock.m_beta)

{
    NS_LOG_FUNCTION(this);
}



TcpNumcc::~TcpNumcc()
{
}

Ptr<TcpCongestionOps>
TcpNumcc::Fork()
{
    return CopyObject<TcpNumcc>(this);
}


void
TcpNumcc::Init(Ptr<TcpSocketState> tcb)
{
    NS_LOG_FUNCTION(this << tcb);
    // Initialize flow size here maybe
    //m_beta = m_b;
}



void
TcpNumcc::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);
    //m_ackedBytesTotal += segmentsAcked * tcb->m_segmentSize;
    //if (tcb->m_flowsize - m_ackedBytesTotal > m_Drise)
    //{
    //    m_beta = m_b;
    //}
    //else {
    //    m_beta = (m_b + m_a - ((tcb->m_flowsize - m_ackedBytesTotal)*m_a/m_Drise));
    //}
    // 1. Obtain the target rate using prices, it is nearly dvf/price
    //if (tcb->m_numcc_prices[0] > 0)
    //m_target = std::min(m_C, (m_C*20*tcb->m_appscale[0]/tcb->m_numcc_prices[0])>>10);
    double factor, factor_sup = 1;
    double mu = 100;
    double mu_sup = 100;
    double p_sup = 1-1/mu_sup;
    double p = 1-1/mu;
    double obs_price = static_cast<double>(tcb->m_numcc_prices[1]);
    double obs_price_sup = static_cast<double>(tcb->m_numcc_prices[0]);
    double delta = static_cast<double>(m_delta);

 
    for (uint32_t iy = 0; iy<mu; iy++){
        factor = factor*(tcb->m_appscale[1]*delta/(p*obs_price));
    }

   
    uint32_t tr = std::round(m_C*factor);
    if (obs_price - obs_price_sup > tcb->m_appscale[1]*delta) 
	tr = 0;
    else
	tr = std::round(m_C*factor);
    //double delta_sup = delta;
    //double delta_sup = std::round(factor*obs_price);
    double delta_sup = tcb->m_appscale[1]*delta;
    //double delta_sup = 400;

    if (obs_price - obs_price_sup < 4) {
        tr = m_C;
        delta_sup = delta;
    }
    //tr = m_C;
   

    for (uint32_t iy = 0; iy<mu_sup; iy++){
        factor_sup = factor_sup*(tcb->m_appscale[0]*delta_sup/(p_sup*obs_price_sup));
    }
    std::cout<<"factor_sup - "<<factor<<" \n";
    uint32_t tr_sup = static_cast<uint32_t>(std::round(factor_sup*tr));
    m_target = std::min(m_C, tr_sup);
   	 //m_target = std::min(m_C, (((m_C*(tcb->m_appscale[1]*30)/tcb->m_numcc_prices[1])>>10)*(((m_C*30*tcb->m_appscale[0])/tcb->m_numcc_prices[0])>>10))/m_C);
    //else
    //	 m_target = m_C;
    m_cur_rate = tcb->m_cWnd*8/rtt.GetMicroSeconds(); //Mbps
    //int64_t curr_rtt = rtt.GetMicroSeconds();
    //m_cur_rate = std::max(tcb->m_segmentSize,  static_cast<uint32_t>(tcb->m_cWnd*(curr_rtt - rtt_min)));
    //rtt_min= std::min(rtt_min, curr_rtt); 
    m_traceTar(m_target, m_cur_rate);

}



//uint32_t
//TcpNumcc::SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
//{
//    NS_LOG_FUNCTION(this << tcb << segmentsAcked);
//
//    if (segmentsAcked >= 1)
//    {
//        uint32_t sndCwnd = tcb->m_cWnd;
//        tcb->m_cWnd =
//            std::min((sndCwnd + (segmentsAcked * tcb->m_segmentSize)), (uint32_t)tcb->m_ssThresh);
//        NS_LOG_INFO("In SlowStart, updated to cwnd " << tcb->m_cWnd << " ssthresh "
//                                                     << tcb->m_ssThresh);
//        return segmentsAcked - ((tcb->m_cWnd - sndCwnd) / tcb->m_segmentSize);
//    }
//
//    return 0;
//}

void
TcpNumcc::CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    
    if (m_suppressIncreaseIfCwndLimited && !tcb->m_isCwndLimited)
    {
        NS_LOG_DEBUG("No increase because current cwnd " << tcb->m_cWnd
                                                         << " is not limiting the flow");
        return;
    }

    //uint32_t w = tcb->m_cWnd / ((tcb->m_segmentSize*m_beta)/1024);
    uint32_t factor, factor2 = 1;
    factor = (std::max(m_cur_rate, m_target) - std::min(m_cur_rate, m_target))/2;
    uint32_t w = (tcb->m_cWnd / tcb->m_segmentSize)/factor;
    uint32_t w2 = (tcb->m_cWnd / tcb->m_segmentSize);
    uint32_t gamma = 950;
    // Floor w to 1 if w == 0
    if (w == 0)
    {
        w = 1;
    }

    NS_LOG_DEBUG("w in segments " << w << " m_cWndCnt " << m_cWndCnt << " segments acked "
                                  << segmentsAcked);
    // Trial of MIMD
    /*
    uint32_t obs_price_sup = tcb->m_numcc_prices[0];
    //uint32_t delta_sup = static_cast<uint32_t>(std::round(tcb->m_appscale[1]*m_delta));
    uint32_t delta_sup = m_delta;
    //factor2 = m_target*delta_sup*1024/(obs_price_sup*m_C);  
    factor2 = m_target*m_delta*1024/(m_cur_rate*m_C);  

    if (m_cWndCnt >= w2)
    {
        m_cWndCnt = 0;
        tcb->m_cWnd = (tcb->m_cWnd*gamma + (1024-gamma)*((tcb->m_cWnd*factor2)>>10))>>10;
        
    }

    m_cWndCnt += segmentsAcked;

    if (m_cWndCnt >= w2)
    {
        uint32_t delta = m_cWndCnt / w2;
	m_cWndCnt -= delta * w2;
        for (int i=0; i < delta; i++){
		tcb->m_cWnd = (tcb->m_cWnd*gamma + (1024-gamma)*((tcb->m_cWnd*factor2)>>10))>>10;
	
	}	
	
    }
    */

    // AIAD
    
    if (m_cWndCnt >= w)
    {
        m_cWndCnt = 0;
        if (m_cur_rate < m_target) { //AI 
        	tcb->m_cWnd += tcb->m_segmentSize;
       	        NS_LOG_DEBUG("Adding 1 segment to m_cWnd");
	}
	else {			     // AD
        	tcb->m_cWnd -= tcb->m_segmentSize;
       	        NS_LOG_DEBUG("Subtracting 1 segment from m_cWnd");
	}
    }
    m_cWndCnt += segmentsAcked;
    NS_LOG_DEBUG("Adding 1 segment to m_cWndCnt");

    if (m_cWndCnt >= w)
    {
        uint32_t delta = m_cWndCnt / w;

        m_cWndCnt -= delta * w;
	if (m_cur_rate < m_target) {
        	tcb->m_cWnd += delta * tcb->m_segmentSize;
	}
	else {
		tcb->m_cWnd -= delta * tcb->m_segmentSize;
	}
        NS_LOG_DEBUG("Subtracting delta * w from m_cWndCnt " << delta * w);
    }
    
    tcb->m_cWnd = std::max<uint32_t>(tcb->m_cWnd, 2*tcb->m_segmentSize);
    NS_LOG_DEBUG("At end of CongestionAvoidance(), m_cWnd: " << tcb->m_cWnd
                                                             << " m_cWndCnt: " << m_cWndCnt);
}

void
TcpNumcc::IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    // Linux tcp_in_slow_start() condition
    //if (tcb->m_cWnd < tcb->m_ssThresh)
    //{
    //    NS_LOG_DEBUG("In slow start, m_cWnd " << tcb->m_cWnd << " m_ssThresh " << tcb->m_ssThresh);
    //    segmentsAcked = SlowStart(tcb, segmentsAcked);
    //}
    //else
    //{
        NS_LOG_DEBUG("In cong. avoidance, m_cWnd " << tcb->m_cWnd << " m_ssThresh "
                                                   << tcb->m_ssThresh);
        CongestionAvoidance(tcb, segmentsAcked);
    //}
}



uint32_t
TcpNumcc::GetSsThresh(Ptr<const TcpSocketState> state, uint32_t bytesInFlight)
{
    NS_LOG_FUNCTION(this << state << bytesInFlight);

    // In Linux, it is written as:  return max(tp->snd_cwnd >> 1U, 2U);
    return std::max<uint32_t>(2 * state->m_segmentSize, state->m_cWnd / 2);
}



//void
//TcpNumcc::SetSuppressIncreaseIfCwndLimited(bool value)
//{
//    NS_LOG_FUNCTION(this << value);
//    m_suppressIncreaseIfCwndLimited = value;
//}

} // namespace ns3
