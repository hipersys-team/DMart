/*
 * Copyright (c) 2019 NITK Surathkal
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Apoorva Bhargava <apoorvabhargava13@gmail.com>
 *         Mohit P. Tahiliani <tahiliani@nitk.edu.in>
 *
 */

#include "tcp-linux-reno.h"

#include "ns3/log.h"
#include "ns3/simulator.h"
#include "ns3/nstime.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("TcpLinuxReno");
NS_OBJECT_ENSURE_REGISTERED(TcpLinuxReno);

TypeId
TcpLinuxReno::GetTypeId()
{
    static TypeId tid = TypeId("ns3::TcpLinuxReno")
                            .SetParent<TcpCongestionOps>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpLinuxReno>()
           	 .AddAttribute("NumPriority",
                          "Number of priority levels",
                          UintegerValue(16),
                          MakeUintegerAccessor(&TcpLinuxReno::m_num_priority),
                          MakeUintegerChecker<uint32_t>());
			return tid;

}

TcpLinuxReno::TcpLinuxReno()
    : TcpCongestionOps(),
      m_ackedBytesTotal(0)
{
    NS_LOG_FUNCTION(this);
}

TcpLinuxReno::TcpLinuxReno(const TcpLinuxReno& sock)
    : TcpCongestionOps(sock),
      m_ackedBytesTotal(sock.m_ackedBytesTotal)
{
    NS_LOG_FUNCTION(this);
}

TcpLinuxReno::~TcpLinuxReno()
{
    m_bwEvent.Cancel();
}

void
TcpLinuxReno::StartBwTimer(Ptr<TcpSocketState> tcb)
{
    prev_time = 0;
    curr_time = 0;
    win_ackbytes = 0;
    m_bwEvent.Cancel();
    m_bwEvent = Simulator::Schedule(MicroSeconds(10), &TcpLinuxReno::BwUpdate, this, tcb);
}

void
TcpLinuxReno::BwUpdate(Ptr<TcpSocketState> tcb)
{
    curr_time = (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0;
    double elapsed = curr_time - prev_time;
    if (elapsed > 0)
    {
        // Sample even when no bytes were ACKed in this interval: a
        // HOL-blocked flow must see its EWMA decay toward zero.
        double bw = (win_ackbytes*8.0/tcb->m_linkRate)/elapsed;
        tcb->m_bw = tcb->m_alpha*(tcb->m_bw) + (1 - tcb->m_alpha)*bw;
        tcb->m_min_bw = std::min<double>(tcb->m_min_bw, tcb->m_bw);
        prev_time = curr_time;
        win_ackbytes = 0;
    }
    if (tcb->m_remain_flowsize > 0)
    {
        m_bwEvent = Simulator::Schedule(MicroSeconds(10), &TcpLinuxReno::BwUpdate, this, tcb);
    }
}

void
TcpLinuxReno::Init(Ptr<TcpSocketState> tcb)
{
    prev_time = 0;
    curr_time = 0;
    if (m_num_priority <= 8)
    {
	//m_thresh.resize(m_num_priotiy, 0);
	std::string filePath2;
        //NS_LOG_INFO("Loading srpt_bid_strategy - " << s << " table");
	filePath2 = "priority_thresholds.txt";
      	std::ifstream file2 (filePath2.c_str ());
      	if (!file2.is_open ())
      	{
      	    NS_FATAL_ERROR ("Could not open SRPT Bid-Table file: " << filePath2);
      	}
      	std::string line2;
      	double th;
      	uint32_t rank;
      	while (std::getline (file2, line2))
      	{
           // Skip comment lines and empty lines
           if (line2.empty () || line2[0] == '#')
           {
               continue;
           }

           // Use a stringstream to parse the line
           std::stringstream ss2(line2);
           std::string token2;


           // Read the fct
           if (std::getline(ss2, token2, ','))
           {
               rank = static_cast<uint32_t>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in threshold file: " << line2);
           }

           // Read the bid
           if (std::getline(ss2, token2, ','))
           {
               th = static_cast<double>(std::stod(token2));
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in threshold file: " << line2);
           }

	   
           m_thresh.push_back(th);

    	}
    }
}

void
TcpLinuxReno::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);
    // Bandwidth EWMA moved to the 10us BwUpdate timer so HOL-blocked flows
    // (no ACKs) still decay; here we only accumulate the acked bytes.
    win_ackbytes += segmentsAcked * tcb->m_segmentSize;
}

uint32_t
TcpLinuxReno::SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    if (segmentsAcked >= 1)
    {
        uint32_t sndCwnd = tcb->m_cWnd;
        tcb->m_cWnd =
            std::min((sndCwnd + (segmentsAcked * tcb->m_segmentSize)), (uint32_t)tcb->m_ssThresh);
        NS_LOG_INFO("In SlowStart, updated to cwnd " << tcb->m_cWnd << " ssthresh "
                                                     << tcb->m_ssThresh);
        return segmentsAcked - ((tcb->m_cWnd - sndCwnd) / tcb->m_segmentSize);
    }

    return 0;
}

void
TcpLinuxReno::CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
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
TcpLinuxReno::IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);
    m_ackedBytesTotal += segmentsAcked * tcb->m_segmentSize;
    double new_deadline = tcb->m_deadline - (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0;
    uint64_t remaining_size=0;
    double est_FCT = 0;
    double remaining_time = 0;

    if (tcb->m_flowsize - m_ackedBytesTotal > 2) {
	remaining_size = tcb->m_flowsize - m_ackedBytesTotal;
	//tcb->m_remain_flowsize = remaining_size;
    	remaining_time = static_cast<double>(remaining_size*8.0/tcb->m_linkRate);
        est_FCT = (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0 + remaining_time;
    	tcb->m_flowFCT = est_FCT;
   
        if (m_num_priority > 8) {
    		if(tcb->m_flowtype == 1)
    			tcb->m_curr_bid = static_cast<uint32_t>(tcb->m_flowsize - m_ackedBytesTotal);
    		else if(tcb->m_flowtype == 0)
    			tcb->m_curr_bid = 5000000;
		else if (tcb->m_flowtype == 2) {
			double new_deadline = tcb->m_deadline - (Simulator::Now().GetSeconds() - tcb->m_startTime)*1000000.0;
			tcb->m_curr_bid = static_cast<uint32_t>(new_deadline*tcb->m_linkRate/8.0);
				
		}
		else if (tcb->m_flowtype == 3) {
			tcb->m_curr_bid = tcb->m_cflow_priority;
		}
	}
	else
	{
		if (tcb->m_flowtype == 0)
		{
			tcb->m_curr_bid = m_num_priority-1;
		}
		else {
		for (uint32_t k = m_num_priority-1 ; k >= 0 ; k--)
		{
			//std::cout<<"Size : " << remaining_size << " Thresh : " << m_thresh[k] << "\n";
			if (remaining_size > m_thresh[k])
			{
				tcb->m_curr_bid = k;
				break;
			}
		}
		}
		
	}


    }
    else {
    }
    if (tcb->m_cWnd < 40 * tcb->m_segmentSize) {
        tcb->m_cWnd = 40 * tcb->m_segmentSize;
    }
    else
    {
      NS_LOG_DEBUG("In cong. avoidance, m_cWnd " << tcb->m_cWnd << " m_ssThresh "
                                                 << tcb->m_ssThresh);
      CongestionAvoidance(tcb, segmentsAcked);
    }
}

std::string
TcpLinuxReno::GetName() const
{
    return "TcpLinuxReno";
}

uint32_t
TcpLinuxReno::GetSsThresh(Ptr<const TcpSocketState> state, uint32_t bytesInFlight)
{
    NS_LOG_FUNCTION(this << state << bytesInFlight);

    // In Linux, it is written as:  return max(tp->snd_cwnd >> 1U, 2U);
    return std::min<uint32_t>(20 * state->m_segmentSize, std::max<uint32_t>(2 * state->m_segmentSize, state->m_cWnd / 2));
    //return 50 * state->m_segmentSize;
}

Ptr<TcpCongestionOps>
TcpLinuxReno::Fork()
{
    return CopyObject<TcpLinuxReno>(this);
}

void
TcpLinuxReno::SetSuppressIncreaseIfCwndLimited(bool value)
{
    NS_LOG_FUNCTION(this << value);
    m_suppressIncreaseIfCwndLimited = value;
}

} // namespace ns3
