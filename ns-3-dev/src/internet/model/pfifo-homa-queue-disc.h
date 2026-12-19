/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef PFIFO_HOMA_QUEUE_DISC_H
#define PFIFO_HOMA_QUEUE_DISC_H

#include "ns3/queue-disc.h"

namespace ns3
{

/**
 * @ingroup homa
 *
 * @brief Strict-priority queue disc for Homa.
 *
 * Packets are enqueued into N FIFO droptail bands according to the TOS
 * field of their IPv4 header, which Homa uses to carry the packet priority
 * (band 0 is served first). Packets from higher priority bands are always
 * dequeued before a packet from a lower priority band.
 *
 * The queue disc capacity (maximum number of packets) is set through the
 * MaxSize attribute. If no internal queues are provided, NumBands DropTail
 * queues with a capacity of MaxSize packets each are created by default.
 */
class PfifoHomaQueueDisc : public QueueDisc
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    /**
     * @brief PfifoHomaQueueDisc constructor
     *
     * Creates a queue with a depth of 1000 packets by default
     */
    PfifoHomaQueueDisc();

    ~PfifoHomaQueueDisc() override;

    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to queue disc limit exceeded

  private:
    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;

    uint8_t m_numBands; //!< The number of priority bands
};

} // namespace ns3

#endif /* PFIFO_HOMA_QUEUE_DISC_H */
