/*
 * Copyright (c) 2025 MIT  
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjoli.yg@gmail.com>
 *
 */

#ifndef TCP_NUMCC_H
#define TCP_NUMCC_H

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
class TcpNumcc : public TcpLinuxReno 
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    TcpNumcc();

    /**
     * @brief Copy constructor.
     * @param sock object to copy.
     */
    TcpNumcc(const TcpNumcc& sock);

    ~TcpNumcc() override;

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
    typedef void (*TarTracedCallback)(uint32_t target_rate, uint32_t curr_rate);

  private:
    uint32_t m_cWndCnt{0}; //!< Linear increase counter
    uint64_t m_ackedBytesTotal;     //!< Total number of acked bytes
    uint32_t m_beta;		  // AI value, 10-bit base
    uint32_t m_target;		  // Target rate
    uint32_t m_cur_rate{0};	  // Current rate
    uint32_t m_C;		  // Bottleneck Link Capacity
    uint32_t m_delta{400};	  // Target number of packets in the queue
    int64_t rtt_min{1000000000};	  // Min RTT in us
    // The below flag exists for classes derived from TcpLinuxReno (such as
    // TcpDctcp) that may not want to suppress cwnd increase, unlike Linux's
    // tcp_reno_cong_avoid()
    bool m_suppressIncreaseIfCwndLimited{
        true}; //!< Suppress window increase if TCP is not cwnd limited 
    TracedCallback<uint32_t, uint32_t> m_traceTar;
};

} // namespace ns3

#endif // TCPNUMCC_H
