/*
 * Copyright (c) 2025 MIT  
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

#ifndef TCP_SRPT_H
#define TCP_SRPT_H

#include "tcp-congestion-ops.h"
#include "tcp-socket-state.h"
#include "tcp-linux-reno.h"

namespace ns3
{

/**
 * @ingroup congestionOps
 *
 * @brief Reno congestion control algorithm
 *
 * This class implement the Reno congestion control type
 * and it mimics the one implemented in the Linux kernel.
 */
class TcpSRPT : public TcpLinuxReno 
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    TcpSRPT();

    /**
     * @brief Copy constructor.
     * @param sock object to copy.
     */
    TcpSRPT(const TcpSRPT& sock);

    ~TcpSRPT() override;

    std::string GetName() const override;
    void Init(Ptr<TcpSocketState> tcb) override;
    void IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked) override;
    void PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt) override;
    uint32_t GetSsThresh(Ptr<const TcpSocketState> tcb, uint32_t bytesInFlight) override;
    Ptr<TcpCongestionOps> Fork() override;

    /**
     * Slow start phase handler
     * @param tcb Transmission Control Block of the connection
     * @param segmentsAcked count of segments acked
     * @return Number of segments acked minus the difference between the receiver and sender Cwnd
     */
    //uint32_t SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked) override;
    /**
     * Congestion avoidance phase handler
     * @param tcb Transmission Control Block of the connection
     * @param segmentsAcked count of segments acked
     */
    void CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked) override;

    /**
     * TcpSocketBase follows the Linux way of setting a flag 'isCwndLimited'
     * when BytesInFlight() >= cwnd.  This flag, if true, will suppress
     * additive increase window updates for this class.  However, some
     * derived classes using the IncreaseWindow() method may not want this
     * behavior, so this method exists to allow subclasses to set it to false.
     *
     * @param value Value to set whether the isCwndLimited condition
     *        suppresses window updates
     */
    //void SetSuppressIncreaseIfCwndLimited(bool value);
    typedef void (*AITracedCallback)(uint32_t beta, uint64_t bytesAcked, uint64_t flowsz);
    typedef void (*dqrateTracedCallback)(int64_t dq_orate, Time rtts, Time obs);

  private:
    uint32_t m_cWndCnt{0}; //!< Linear increase counter
    uint64_t m_ackedBytesTotal;     //!< Total number of acked bytes
    uint64_t m_Drise;     //!< Rising threshold in Bytes 
    uint32_t m_a;		  // Slope of AI function, 10 bit precision
    uint32_t m_b;		  // Intercept of AI function,  10 bit precision
    uint32_t m_beta;		  // AI value, 10-bit base
    int32_t m_dq_orate;		  // AI value, 10-bit base
    int64_t m_max_qdelay;		  // AI value, 10-bit base
    int64_t m_max_lastqdelay;		  // AI value, 10-bit base
    Time m_lastobsRTT;
    Time m_lastobststamp;
    uint32_t m_avg_enabled;
    uint32_t m_state;
    uint32_t m_statecnt;
    //uint32_t segments_recvd;
    // The below flag exists for classes derived from TcpLinuxReno (such as
    // TcpDctcp) that may not want to suppress cwnd increase, unlike Linux's
    // tcp_reno_cong_avoid()
    bool m_suppressIncreaseIfCwndLimited{
        true}; //!< Suppress window increase if TCP is not cwnd limited 
    TracedCallback<uint32_t, uint64_t, uint64_t> m_traceAI;
    TracedCallback<int64_t, Time, Time> m_tracedqrate;
};

} // namespace ns3

#endif // TCPSRPT_H
