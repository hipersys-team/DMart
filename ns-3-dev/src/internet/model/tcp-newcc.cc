/*
 * Copyright (c) 2025 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

#include "tcp-srpt.h"
#include "tcp-socket-state.h"

#include "ns3/log.h"
#include "ns3/simulator.h"
#include "ns3/nstime.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpNewcc");
NS_OBJECT_ENSURE_REGISTERED(TcpNewcc);

TypeId
TcpNewcc::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpNewcc")
                            .SetParent<TcpLinuxReno>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpNewcc>()
            		    .AddAttribute("Mltcp_Slope",
            		                  "Slope Parameter",
            		                  UintegerValue(2048),
            		                  MakeUintegerAccessor(&TcpNewcc::m_a),
            		                  MakeUintegerChecker<uint32_t>(0, 65536))
            		    .AddAttribute("Mltcp_Intercept",
            		                  "Intercept Parameter",
            		                  UintegerValue(512),
            		                  MakeUintegerAccessor(&TcpNewcc::m_b),
            		                  MakeUintegerChecker<uint32_t>(0, 16384))
            		    .AddAttribute("Mltcp_Rising_Threshold",
            		                  "Drise_parameter",
            		                  UintegerValue(65536),
            		                  MakeUintegerAccessor(&TcpNewcc::m_Drise),
					  MakeUintegerChecker<uint64_t>(0, 900000000))
            		    .AddTraceSource("AdditiveIncrease",
            		                    "Current Additive Increase Value",
            		                    MakeTraceSourceAccessor(&TcpNewcc::m_traceAI),
            		                    "ns3::TcpNewcc::AITracedCallback")
            		    .AddTraceSource("DqRate",
            		                    "Current queuing delay increase rate",
            		                    MakeTraceSourceAccessor(&TcpNewcc::m_tracedqrate),
            		                    "ns3::TcpNewcc::dqrateTracedCallback");


    return tid;
}


std::string
TcpNewcc::GetName() const
{
    return "TcpNewcc";
}


TcpNewcc::TcpNewcc()
    : TcpLinuxReno(),
      m_ackedBytesTotal(0),
      m_beta(1)

{
    NS_LOG_FUNCTION(this);
}

TcpNewcc::TcpNewcc(const TcpNewcc& sock)
    : TcpLinuxReno(sock),
      m_ackedBytesTotal(sock.m_ackedBytesTotal),
      m_a(sock.m_a),
      m_b(sock.m_b),
      m_Drise(sock.m_Drise),
      m_beta(sock.m_beta),
      m_dq_orate(sock.m_dq_orate),
      m_max_qdelay(sock.m_max_qdelay),
      m_max_lastqdelay(sock.m_max_lastqdelay),
      m_lastobsRTT(sock.m_lastobsRTT),
      m_lastobststamp(sock.m_lastobststamp),
      m_avg_enabled(sock.m_avg_enabled),
      m_state(sock.m_state),
      m_statecnt(sock.m_statecnt)

{
    NS_LOG_FUNCTION(this);
}



TcpNewcc::~TcpNewcc()
{
}

Ptr<TcpCongestionOps>
TcpNewcc::Fork()
{
    return CopyObject<TcpNewcc>(this);
}


void
TcpNewcc::Init(Ptr<TcpSocketState> tcb)
{
    NS_LOG_FUNCTION(this << tcb);
    // Initialize flow size here maybe
    m_beta = m_b;
    m_lastobststamp = Simulator::Now();
    m_lastobsRTT = tcb->m_lastRtt;
    m_dq_orate = 0;
    m_max_qdelay = 0;
    m_max_lastqdelay = 0;
    m_avg_enabled = false;
    m_state = 0;
    m_statecnt = 0;
}



void
TcpNewcc::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);
    m_ackedBytesTotal += segmentsAcked * tcb->m_segmentSize;
    Time curr_time = Simulator::Now();
    int64_t qdelay_rate = 0;
    if (tcb->m_flowsize > m_ackedBytesTotal) {
    	if (tcb->m_flowsize - m_ackedBytesTotal > m_Drise)
    	{
    	    m_beta = m_b;
    	}
    	else {
    	    m_beta = (m_b + m_a - ((tcb->m_flowsize - m_ackedBytesTotal)*m_a/m_Drise));
    	}
    }

    // MEthod - 1
    /*
    Time obsPeriod = Time(10*(tcb->m_minRtt.GetDouble()));
    if (curr_time - m_lastobststamp >  m_lastobsRTT) {
	qdelay_rate = ((rtt.GetMicroSeconds() - m_lastobsRTT.GetMicroSeconds())*128)/15;
        std::cout<< "Qdelay rate value: " << qdelay_rate << " Beta: "<< m_beta << std::endl;
        if (qdelay_rate > m_beta) {
        	m_dq_orate = m_dq_orate/2 + (qdelay_rate - (int64_t)m_beta)/2;
 	}
	else {
		m_dq_orate = 0;
	}
        std::cout<< "Last RTT obs: " <<  m_lastobsRTT.GetMicroSeconds() << " sRTT: " << rtt.GetMicroSeconds() << " Qdelay double value: " << m_dq_orate << std::endl;
        m_lastobststamp = curr_time; 
	m_lastobsRTT = rtt;
        m_tracedqrate(m_dq_orate, tcb->m_lastcongRtt, obsPeriod); 
    }
    */
   

    // MEthod - 2 
    //Time obsPeriod = Time(1.0*(tcb->m_minRtt.GetDouble()));
    Time obsPeriod = Time(1.0*rtt.GetDouble());
    int32_t m_dq_orate_raw = 0;
    m_max_qdelay = std::max(m_max_qdelay, rtt.GetMicroSeconds() - tcb->m_minRtt.GetMicroSeconds());
    //m_max_qdelay = m_max_qdelay + (rtt.GetMicroSeconds() - tcb->m_minRtt.GetMicroSeconds());
    if (curr_time - m_lastobststamp >  obsPeriod) {
	qdelay_rate = ((m_max_qdelay - m_max_lastqdelay)*128)/15;

        std::cout<< "Max qdelay " << m_max_qdelay << std::endl;
        std::cout<< "Qdelay rate value: " << qdelay_rate << " Beta: "<< m_beta << std::endl;
        if (qdelay_rate > m_beta) {
        	m_dq_orate_raw = qdelay_rate - (int64_t)m_beta;
 	}
	else {
		m_dq_orate_raw = 0;
	}
        if (m_avg_enabled == 2) {
		m_dq_orate = m_dq_orate*31/32 + m_dq_orate_raw/32;
	}

        if (m_state == 0) {
		if (m_dq_orate > m_beta) {
			m_statecnt = m_statecnt + 1;
		}
		else {
			m_statecnt = 0;
		}
		if (m_statecnt > 4) {
			m_state = 1;
			m_statecnt = 0;
		}
	}
        else if (m_state == 1) {
		if (m_dq_orate < m_beta) {
			m_statecnt = m_statecnt + 1;
		}
		else {
			m_statecnt = 0;
		}
		if (m_statecnt > 4) {
			m_state = 0;
			m_statecnt = 0;
		}

	}
        std::cout<< "Last RTT obs: " <<  m_lastobsRTT.GetMicroSeconds() << " sRTT: " << rtt.GetMicroSeconds() << " Qdelay double value: " << m_dq_orate << std::endl;
        m_lastobststamp = curr_time; 
	m_lastobsRTT = rtt;
        m_max_lastqdelay = m_max_qdelay;
        m_max_qdelay = 0;
        m_tracedqrate(m_dq_orate, tcb->m_lastcongRtt, obsPeriod); 
    }

}



//uint32_t
//TcpMltcp::SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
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
TcpNewcc::CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    if (m_suppressIncreaseIfCwndLimited && !tcb->m_isCwndLimited)
    {
        NS_LOG_DEBUG("No increase because current cwnd " << tcb->m_cWnd
                                                         << " is not limiting the flow");
        return;
    }

    uint32_t w = tcb->m_cWnd / ((tcb->m_segmentSize*m_beta)/1024);
    //uint32_t w = tcb->m_cWnd / tcb->m_segmentSize;
    m_traceAI(m_beta, m_ackedBytesTotal, tcb->m_flowsize);
    // Floor w to 1 if w == 0
    if (w == 0)
    {
        w = 1;
    }

    NS_LOG_DEBUG("w in segments " << w << " m_cWndCnt " << m_cWndCnt << " segments acked "
                                  << segmentsAcked);
    if (m_cWndCnt >= w)
    {
        m_cWndCnt = 0;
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
    NS_LOG_DEBUG("At end of CongestionAvoidance(), m_cWnd: " << tcb->m_cWnd
                                                             << " m_cWndCnt: " << m_cWndCnt);
}
	
void
TcpNewcc::IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);
    if (m_avg_enabled==1) {
   	m_avg_enabled = 2;
    }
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
    //if (m_dq_orate > m_beta) {
    //	tcb->m_cWnd = 2 * tcb->m_segmentSize;	
    //}
    //else {
    //    CongestionAvoidance(tcb, segmentsAcked);
    //}

    //if (m_state == 1) {
    //	tcb->m_cWnd = 2 * tcb->m_segmentSize;	
    //}
    //else {
    //    CongestionAvoidance(tcb, segmentsAcked);
    //}
}



uint32_t
TcpNewcc::GetSsThresh(Ptr<const TcpSocketState> state, uint32_t bytesInFlight)
{
    NS_LOG_FUNCTION(this << state << bytesInFlight);

    // In Linux, it is written as:  return max(tp->snd_cwnd >> 1U, 2U);
    if (m_avg_enabled==0) {
    	m_avg_enabled = 1;
    }
    return std::max<uint32_t>(2 * state->m_segmentSize, state->m_cWnd / 2);
}



//void
//TcpMltcp::SetSuppressIncreaseIfCwndLimited(bool value)
//{
//    NS_LOG_FUNCTION(this << value);
//    m_suppressIncreaseIfCwndLimited = value;
//}

} // namespace ns3
