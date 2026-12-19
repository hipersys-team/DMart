/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef NUMCC_QUEUE_DISC_H
#define NUMCC_QUEUE_DISC_H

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
class NumccQueueDisc : public QueueDisc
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
    NumccQueueDisc();

    ~NumccQueueDisc() override;

    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to queue disc limit exceeded

  private:
    std::map<uint16_t, uint16_t> numcc_appid_counters;
    
    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;
};

} // namespace ns3

#endif /* NUMCC_QUEUE_DISC_H */
