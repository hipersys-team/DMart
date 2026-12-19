/*
 * Copyright (c) 2019 NITK Surathkal
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Apoorva Bharagava <apoorvabhargava13@gmail.com>
 *         Mohit P. Tahiliani <tahiliani@nitk.edu.in>
 *
 */

#ifndef TCPLINUXRENO_H
#define TCPLINUXRENO_H

#include "tcp-congestion-ops.h"
#include "tcp-socket-state.h"

#include "ns3/event-id.h"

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
class TcpLinuxReno : public TcpCongestionOps
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    TcpLinuxReno();

    /**
     * @brief Copy constructor.
     * @param sock object to copy.
     */
    TcpLinuxReno(const TcpLinuxReno& sock);

    ~TcpLinuxReno() override;

    std::string GetName() const override;

    void IncreaseWindow(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked) override;
    void Init(Ptr<TcpSocketState> tcb) override;
    uint32_t GetSsThresh(Ptr<const TcpSocketState> tcb, uint32_t bytesInFlight) override;
    Ptr<TcpCongestionOps> Fork() override;

    /**
     * (Re)start the 10us bandwidth sampling timer. Called from
     * TcpSocketBase::SetFlowInit (sender side only), once the flow size and
     * start time are known.
     */
    void StartBwTimer(Ptr<TcpSocketState> tcb);



  protected:
    /**
     * Slow start phase handler
     * @param tcb Transmission Control Block of the connection
     * @param segmentsAcked count of segments acked
     * @return Number of segments acked minus the difference between the receiver and sender Cwnd
     */
    virtual uint32_t SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked);
    /**
     * Congestion avoidance phase handler
     * @param tcb Transmission Control Block of the connection
     * @param segmentsAcked count of segments acked
     */
    virtual void CongestionAvoidance(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked);
    void PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt) override; 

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
    void SetSuppressIncreaseIfCwndLimited(bool value);

    /**
     * Timer-driven bandwidth EWMA update, fired every 10us regardless of ACK
     * arrival, so HOL-blocked (starved) flows decay toward zero instead of
     * freezing at the last ACK's estimate. Shared by derived classes
     * (TcpMarket, TcpDctcp), which only accumulate win_ackbytes in PktsAcked.
     */
    void BwUpdate(Ptr<TcpSocketState> tcb);

    double prev_time{0};
    double curr_time{0};
    uint32_t win_ackbytes{0};
    EventId m_bwEvent;

  private:
    uint32_t m_cWndCnt{0}; //!< Linear increase counter
    uint64_t m_ackedBytesTotal;     //!< Total number of acked bytes
    uint32_t m_C;		  // Bottleneck Link Capacity
    uint32_t m_num_priority{8};
    std::vector<double> m_thresh;
    // The below flag exists for classes derived from TcpLinuxReno (such as
    // TcpDctcp) that may not want to suppress cwnd increase, unlike Linux's
    // tcp_reno_cong_avoid()
    bool m_suppressIncreaseIfCwndLimited{
        true}; //!< Suppress window increase if TCP is not cwnd limited

};

} // namespace ns3

#endif // TCPLINUXRENO_H
