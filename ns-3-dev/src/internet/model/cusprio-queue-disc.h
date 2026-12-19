/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef CUSPRIO_QUEUE_DISC_H
#define CUSPRIO_QUEUE_DISC_H

#include "ns3/queue-disc.h"
#include "tcp-header.h"
#include <vector>

namespace ns3
{

/**
 * @ingroup traffic-control
 *
 * Simple queue disc implementing the FIFO (First-In First-Out) policy.
 *
 */
// TODO overlead = and > operators in this class - Sanjoli


class CusPrioQueueDisc : public QueueDisc
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();
    /**
     * @brief FifoQueueDisc constructor
     *
     * Creates a queue with a depth of 1000 packets by default
     */
    CusPrioQueueDisc();

    ~CusPrioQueueDisc() override;

    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to queue disc limit exceeded
    static constexpr const char* INVALID_PRIORITY_DROP =
        "Invalid priority seen"; //!< Packet dropped due to queue disc limit exceeded

  private:
    uint32_t m_num_queues;

    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;
};

} // namespace ns3

#endif /* CUSPRIO_QUEUE_DISC_H */
