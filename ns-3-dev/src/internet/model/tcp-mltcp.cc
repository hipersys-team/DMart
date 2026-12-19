/*
 * Copyright (c) 2025 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

#include "tcp-mltcp.h"
#include "tcp-socket-state.h"

#include "ns3/log.h"
#include "ns3/simulator.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpMltcp");
NS_OBJECT_ENSURE_REGISTERED(TcpMltcp);

TypeId
TcpMltcp::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpMltcp")
                            .SetParent<TcpLinuxReno>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpMltcp>()
            		    .AddAttribute("Mltcp_Slope",
            		                  "Slope Parameter",
            		                  UintegerValue(2048),
            		                  MakeUintegerAccessor(&TcpMltcp::m_a),
            		                  MakeUintegerChecker<uint32_t>(0, 65536))
            		    .AddAttribute("Mltcp_Intercept",
            		                  "Intercept Parameter",
            		                  UintegerValue(512),
            		                  MakeUintegerAccessor(&TcpMltcp::m_b),
            		                  MakeUintegerChecker<uint32_t>(0, 16384))
            		    .AddAttribute("Mltcp_Rising_Threshold",
            		                  "Drise_parameter",
            		                  UintegerValue(65536),
            		                  MakeUintegerAccessor(&TcpMltcp::m_Drise),
					  MakeUintegerChecker<uint64_t>(0, 900000000))
            		    .AddTraceSource("AdditiveIncrease",
            		                    "Current Additive Increase Value",
            		                    MakeTraceSourceAccessor(&TcpMltcp::m_traceAI),
            		                    "ns3::TcpMltcp::AITracedCallback");

    return tid;
}


std::string
TcpMltcp::GetName() const
{
    return "TcpMltcp";
}


TcpMltcp::TcpMltcp()
    : TcpLinuxReno(),
      m_ackedBytesTotal(0),
      m_beta(1)

{
    NS_LOG_FUNCTION(this);
}

TcpMltcp::TcpMltcp(const TcpMltcp& sock)
    : TcpLinuxReno(sock),
      m_ackedBytesTotal(sock.m_ackedBytesTotal),
      m_a(sock.m_a),
      m_b(sock.m_b),
      m_Drise(sock.m_Drise),
      m_beta(sock.m_beta)

{
    NS_LOG_FUNCTION(this);
}



TcpMltcp::~TcpMltcp()
{
}

Ptr<TcpCongestionOps>
TcpMltcp::Fork()
{
    return CopyObject<TcpMltcp>(this);
}


void
TcpMltcp::Init(Ptr<TcpSocketState> tcb)
{
    NS_LOG_FUNCTION(this << tcb);
    // Initialize flow size here maybe
    //m_beta = m_b;
}



void
TcpMltcp::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);
    m_ackedBytesTotal += segmentsAcked * tcb->m_segmentSize;
    if (tcb->m_flowsize - m_ackedBytesTotal > m_Drise)
    {
        m_beta = m_b;
    }
    else {
        m_beta = (m_b + m_a - ((tcb->m_flowsize - m_ackedBytesTotal)*m_a/m_Drise));
    }
    //m_beta = m_b + (m_a * m_ackedBytesTotal)/m_flowSizeBytes;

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
TcpMltcp::CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    if (m_suppressIncreaseIfCwndLimited && !tcb->m_isCwndLimited)
    {
        NS_LOG_DEBUG("No increase because current cwnd " << tcb->m_cWnd
                                                         << " is not limiting the flow");
        return;
    }

    //uint32_t w = tcb->m_cWnd / ((tcb->m_segmentSize*m_beta)/1024);
    uint32_t w = tcb->m_cWnd / tcb->m_segmentSize;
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
TcpMltcp::IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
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
TcpMltcp::GetSsThresh(Ptr<const TcpSocketState> state, uint32_t bytesInFlight)
{
    NS_LOG_FUNCTION(this << state << bytesInFlight);

    // In Linux, it is written as:  return max(tp->snd_cwnd >> 1U, 2U);
    return std::max<uint32_t>(2 * state->m_segmentSize, state->m_cWnd / 2);
}



//void
//TcpMltcp::SetSuppressIncreaseIfCwndLimited(bool value)
//{
//    NS_LOG_FUNCTION(this << value);
//    m_suppressIncreaseIfCwndLimited = value;
//}

} // namespace ns3
