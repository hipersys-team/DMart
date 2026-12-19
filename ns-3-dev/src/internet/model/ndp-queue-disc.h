/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Switch-side queue discipline for NDP, following the switch service model
 * described in Section 3.1 of the paper (see ndp-header.h for the full
 * citation): two bands serviced by weighted round robin (paper default
 * 10:1, headers:data), and packet trimming instead of tail-drop on the
 * data band.
 */

#ifndef NDP_QUEUE_DISC_H
#define NDP_QUEUE_DISC_H

#include "ns3/ipv4.h"
#include "ns3/queue-disc.h"
#include "ns3/queue.h"
#include "ns3/random-variable-stream.h"

#include <deque>

namespace ns3
{

/**
 * @ingroup ndp
 * @brief A Queue<QueueDiscItem> that additionally exposes DequeueBack(),
 *        needed for NdpQueueDisc's trim-the-tail path (Sec 3.1). The
 *        standard DropTailQueue only ever operates on the front; NDP's
 *        50/50 rule needs the back too.
 *
 * DequeueBack() behaves like Dequeue(), not Remove(): the item is being
 * repurposed (trimmed and moved to the control band), not discarded, so it
 * does not fire the drop trace.
 */
class NdpDataQueue : public Queue<QueueDiscItem>
{
  public:
    static TypeId GetTypeId();

    NdpDataQueue();
    ~NdpDataQueue() override;

    bool Enqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> Dequeue() override;
    Ptr<QueueDiscItem> Remove() override;
    Ptr<const QueueDiscItem> Peek() const override;

    /**
     * @return The item at the tail of the queue (removed), or nullptr if empty
     */
    Ptr<QueueDiscItem> DequeueBack();

  private:
    using Queue<QueueDiscItem>::GetContainer;
    using Queue<QueueDiscItem>::DoEnqueue;
    using Queue<QueueDiscItem>::DoDequeue;
    using Queue<QueueDiscItem>::DoRemove;
    using Queue<QueueDiscItem>::DoPeek;
};

/**
 * @ingroup ndp
 *
 * @brief Two-band weighted-round-robin queue disc with packet trimming, for
 *        NDP.
 *
 * Packets are classified by the IP TOS byte into a DATA band (untagged:
 * DATA packets not yet trimmed) and a CONTROL band (NDP_CONTROL_TOS: ACK,
 * NACK, and PULL packets), mirroring the paper's split between a data queue
 * and a "higher priority queue for trimmed headers, ACKs and NACKs".
 *
 * Accounting note: QueueDisc::Enqueue() asserts that every packet it
 * receives is accounted for as exactly one enqueue-or-drop, in both packet
 * count and bytes -- an invariant that assumes a packet's size doesn't
 * change between being "received" and being "enqueued". Trimming
 * deliberately violates that assumption (a DATA packet shrinks to a bare
 * header), so this class only ever calls the real, stats-tracked
 * Enqueue()/DropBeforeEnqueue() path (via AddInternalQueue) using an item's
 * *original* size -- shrinking it via in-place packet mutation only
 * *after* it has already been admitted (see TrimInPlace()), so the
 * already-fired trace recorded the correct (original) size. A trimmed
 * *tail* packet (already counted as enqueued once, when it first arrived)
 * is relocated to the control band through a small side channel
 * (m_trimmedTailQueue) that deliberately bypasses stats entirely on both
 * ends, since relocating it isn't a new top-level arrival.
 *
 * Dequeue is weighted round robin: while both bands are non-empty, the
 * control band (including m_trimmedTailQueue) is serviced up to
 * m_wrrRatio times before one data packet is let through (paper default
 * 10:1); either band is drained immediately, uncontended, if the other is
 * empty.
 */
class NdpQueueDisc : public QueueDisc
{
  public:
    static TypeId GetTypeId();

    NdpQueueDisc();
    ~NdpQueueDisc() override;

    /**
     * @return The number of DATA packets trimmed to header-only since
     *         construction. Exposed for validation: the paper's emergent
     *         behavior is heavy trimming during the first RTT of a
     *         connection, dropping to near-zero once PULL pacing catches up.
     */
    uint32_t GetTrimCount() const;

    /**
     * @brief Wire up return-to-sender (Sec 3.2.4): when the control band's
     *        shared capacity is exhausted, instead of dropping a trimmed
     *        header outright, this switch will look up a route back to
     *        the original sender and bounce the header there directly.
     *        Optional -- if never called, overflow just falls back to a
     *        genuine drop (see GetTrulyLostCount()).
     * @param ipv4 This node's own IPv4 stack (used for the routing lookup
     *             and to originate the bounced packet)
     */
    void SetSwitchIpv4(Ptr<Ipv4> ipv4);

    /// @return How many times return-to-sender was attempted (regardless
    ///         of whether a route back was actually found).
    uint32_t GetReturnToSenderCount() const;

    /// @return How many trimmed headers were genuinely lost: control band
    ///         full AND (no SetSwitchIpv4() configured, or no route back
    ///         to the original sender could be found).
    uint32_t GetTrulyLostCount() const;

    static constexpr uint32_t DATA_BAND = 0;
    static constexpr uint32_t CONTROL_BAND = 1;

    static constexpr const char* LIMIT_EXCEEDED_DROP = "Queue disc limit exceeded";

  private:
    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;

    /**
     * @brief Cut an *already-admitted* queue-disc item down to header-only
     *        in place: removes the NdpHeader, discards the payload, sets
     *        TRIMMED, and re-adds the (now much smaller) header. Must only
     *        be called on an item that has already been counted as
     *        enqueued at its original size (see the class doc comment).
     */
    void TrimInPlace(Ptr<QueueDiscItem> item) const;

    /**
     * @brief Attempt Sec 3.2.4's return-to-sender: spoof the original
     *        receiver's address as the source (per the paper: "swap the
     *        sender and receiver's addresses"), route back to the
     *        original sender, and send the (already-trimmed) header
     *        directly there, bypassing the control band entirely. Falls
     *        back to a genuine, counted loss if SetSwitchIpv4() was never
     *        called or no route back exists.
     * @param item An already-admitted, already-trimmed item whose
     *             relocation to the control band failed for lack of room
     */
    void ReturnToSender(Ptr<QueueDiscItem> item);

    /// Dequeue from whichever control-class source (the trimmed-tail side
    /// channel, or the real control band) has something waiting.
    Ptr<QueueDiscItem> DequeueControl();
    /// Total items waiting across both control-class sources.
    uint32_t GetControlOccupancy() const;

    uint32_t m_dataMaxPackets;    //!< DATA band capacity in packets (paper default: 8)
    uint32_t m_controlMaxPackets; //!< CONTROL band capacity in packets, shared across both
                                  //!< control-class sources (paper Sec 3.2.4: ~1125)
    uint32_t m_wrrRatio;          //!< Control packets serviced per data packet (paper default: 10)

    Ptr<UniformRandomVariable> m_coinFlip; //!< 50/50 trim-newest-vs-trim-tail choice

    Ptr<NdpDataQueue> m_dataQueuePtr; //!< Cached concrete pointer, for DequeueBack()

    /// Trimmed tail packets awaiting delivery on the control band. Kept
    /// separate from the real (AddInternalQueue-backed) control band
    /// because relocating an already-counted packet must not touch
    /// QueueDisc's private per-Enqueue()-call stats a second time.
    std::deque<Ptr<QueueDiscItem>> m_trimmedTailQueue;

    Ptr<Ipv4> m_switchIpv4; //!< This node's IPv4 stack, for return-to-sender; null disables it

    uint32_t m_controlServicedSinceData; //!< WRR counter, resets each time a data packet is sent
    uint32_t m_trimCount;                 //!< Total DATA packets trimmed to header-only so far
    uint32_t m_returnToSenderCount;        //!< Total return-to-sender attempts
    uint32_t m_trulyLostCount;             //!< Total headers lost with no recovery attempted/possible
};

} // namespace ns3

#endif /* NDP_QUEUE_DISC_H */
