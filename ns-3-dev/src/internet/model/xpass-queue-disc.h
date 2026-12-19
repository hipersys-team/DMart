/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Switch-side queue discipline for ExpressPass, following the reference
 * ns-2 implementation's queue/xpass-drop-tail.{cc,h}.
 */

#ifndef XPASS_QUEUE_DISC_H
#define XPASS_QUEUE_DISC_H

#include "ns3/data-rate.h"
#include "ns3/event-id.h"
#include "ns3/nstime.h"
#include "ns3/queue-disc.h"

namespace ns3
{

/**
 * @ingroup xpass
 *
 * @brief Two-band strict-priority queue disc for ExpressPass.
 *
 * Every packet is classified by the IP TOS byte into a DATA band (all
 * CREDIT_REQUEST/DATA/CREDIT_STOP/NACK packets) and a CREDIT band (CREDIT
 * packets only), mirroring the reference's split by ns-2 packet type.
 *
 * The DATA band is a plain, larger drop-tail queue with strict priority --
 * it is always dequeued first if non-empty. The CREDIT band is a small
 * drop-tail queue (bounding how many un-consumed credits can pile up at a
 * port) additionally gated by a token bucket refilling at CreditTokenRate:
 * a credit can only leave the queue once enough tokens have accumulated.
 * Credits that overflow the small buffer are plain-dropped -- this drop is
 * the actual congestion signal XPassRecvSession observes indirectly, via
 * gaps in the credit sequence numbers echoed back on returning DATA
 * packets (see xpass-l4-protocol.cc).
 */
class XPassQueueDisc : public QueueDisc
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    XPassQueueDisc();
    ~XPassQueueDisc() override;

    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to a band's limit being exceeded

    static constexpr uint32_t DATA_BAND = 0;   //!< Internal queue index for non-credit packets
    static constexpr uint32_t CREDIT_BAND = 1; //!< Internal queue index for CREDIT packets

  private:
    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;

    QueueSize m_creditQueueMaxSize; //!< Capacity of the CREDIT band (reference default: 840B)
    DataRate m_creditTokenRate;     //!< Token bucket refill rate for the CREDIT band
    uint32_t m_maxCreditTokens;     //!< Token bucket capacity in bytes

    uint32_t m_creditTokens; //!< Current number of tokens (bytes) in the credit bucket
    Time m_timeCheckPoint;   //!< Last time the token bucket was updated
    EventId m_wakeEvent;     //!< Scheduled re-check once enough tokens will be available
};

} // namespace ns3

#endif /* XPASS_QUEUE_DISC_H */
