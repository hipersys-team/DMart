/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors:  Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef MARKET_QUEUE_DISC_H
#define MARKET_QUEUE_DISC_H

#include "ns3/queue-disc.h"
#include "ns3/queue.h"
#include "tcp-header.h"
#include <list>
#include <vector>
#include <unordered_map>

namespace ns3
{

/**
 * @ingroup traffic-control
 *
 * DMart auction queue discs.
 *
 * MarketQueueDisc runs a per-port (k+1)-th-price auction every AuctionDuration
 * microseconds over the bids carried in TcpOptionBid PROBE packets and schedules
 * data by auction outcome with strict priority (control, winners, losers).
 * MarketQueueDiscWithPriority runs the same auction in front of a single
 * PIFO-style MarketDataQueue (winners FIFO first, then the highest-bidding loser,
 * lowest-ranked packet pushed out on overflow). auction_record holds one
 * (bid, flow id, application id) entry of the running / registered auction state.
 * See the corresponding .cc files for the full description.
 *
 */


class MarketDataQueue : public Queue<QueueDiscItem>
{
  public:
    static TypeId GetTypeId();

    MarketDataQueue();
    ~MarketDataQueue() override;

    bool Enqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> Dequeue() override;
    Ptr<QueueDiscItem> Remove() override;
    Ptr<const QueueDiscItem> Peek() const override;

    void ObserveBid(uint16_t flowId, uint32_t bid);
    void ObserveAuctionStatus(uint16_t flowId, uint8_t auctionStatus);
    void SetEnqueueFlowId(uint16_t flowId);

  private:
    using Queue<QueueDiscItem>::GetContainer;
    using Queue<QueueDiscItem>::DoEnqueue;
    using Queue<QueueDiscItem>::DoDequeue;
    using Queue<QueueDiscItem>::DoRemove;
    using Queue<QueueDiscItem>::DoPeek;
    using Queue<QueueDiscItem>::DropBeforeEnqueue;

    NS_LOG_TEMPLATE_DECLARE; //!< redefinition of the log component

    uint32_t GetLatestBid(uint16_t flowId) const;
    uint16_t FlowIdAt(uint32_t index) const;
    uint8_t AuctionStatusAt(uint32_t index) const;
    ConstIterator IteratorAt(uint32_t index) const;
    uint32_t SelectPacketIndex() const;
    uint32_t SelectDropVictimIndex() const;
    bool StrictlyBetter(uint16_t flowId,
                        uint8_t auctionStatus,
                        uint16_t otherFlowId,
                        uint8_t otherAuctionStatus) const;

    std::list<uint16_t> m_flowIds;
    std::unordered_map<uint16_t, uint32_t> m_latestBid;
    std::unordered_map<uint16_t, uint8_t> m_latestAuctionStatus;
    uint16_t m_enqueueFlowId{0};
};


class auction_record
{
  public:
    /**
     * @brief Constructor - builds an auction record with the given parameters
     * @param mybid bid
     * @param myfid flow id
     * @param myaid application id
     */
    auction_record();
    auction_record(uint32_t mybid, uint16_t myfid, uint16_t myaid);
    /**
     * @brief Copy constructor
     * @param h the object to copy
     */
    auction_record(const auction_record& h); // Copy constructor
  public:
    uint32_t bid; //!< bid
    uint16_t flowid;       //!< flow id
    uint16_t appid;       //!< application id
};

class MarketQueueDisc : public QueueDisc
{
  public:
    /**
     * @brief Get the type ID.
     * @return the TypeId
     */
    static TypeId GetTypeId();
    /**
     * @brief MarketQueueDisc constructor
     *
     * Creates a queue with a depth of 100 packets by default
     */
    MarketQueueDisc();

    ~MarketQueueDisc() override;

    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to queue disc limit exceeded
    typedef void (*AuctionTracedCallback)(uint32_t maxbid, uint32_t price, uint16_t maxfid, uint32_t rmaxbid, uint32_t rsecondmaxbid, uint16_t rmaxfid, uint16_t rsecondmaxfid);

  private:
    std::vector<auction_record> m_curr_max;		//!< Running maximum bid observed so far
    std::vector<auction_record> m_reg_max;		//!< Registered maximum bid observed in last auction
    uint32_t m_oversub_default;		//!< The oversubscription index
    uint32_t m_oversub;		//!< The oversubscription index
    uint32_t m_id{0};
    double m_queue_occupancy{0};
    std::vector<double> m_buffer;
    int64_t m_this_auction_tstamp{0};	//!< The timestamp of last auction decision
    int64_t m_Tdelta;			//!< Time slot reward of auction
    uint32_t m_active_flows{0};
    uint32_t m_mode{0};

    std::vector<uint32_t> m_grey;

    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;
    TracedCallback<uint32_t, uint32_t, uint16_t, uint32_t, uint32_t, uint16_t, uint16_t> m_traceAuction;
};

class MarketQueueDiscWithPriority : public QueueDisc
{
  public:
    static TypeId GetTypeId();
    MarketQueueDiscWithPriority();
    ~MarketQueueDiscWithPriority() override;

    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded";
    typedef void (*AuctionTracedCallback)(uint32_t maxbid, uint32_t price, uint16_t maxfid, uint32_t rmaxbid, uint32_t rsecondmaxbid, uint16_t rmaxfid, uint16_t rsecondmaxfid);

  private:
    Ptr<MarketDataQueue> m_dataQueue;
    std::vector<auction_record> m_curr_max;
    std::vector<auction_record> m_reg_max;
    uint32_t m_oversub_default;
    uint32_t m_oversub;
    uint32_t m_id{0};
    double m_queue_occupancy{0};
    std::vector<double> m_buffer;
    int64_t m_this_auction_tstamp{0};
    int64_t m_Tdelta;
    uint32_t m_active_flows{0};
    uint32_t m_mode{0};

    std::vector<uint32_t> m_grey;

    bool DoEnqueue(Ptr<QueueDiscItem> item) override;
    Ptr<QueueDiscItem> DoDequeue() override;
    Ptr<const QueueDiscItem> DoPeek() override;
    bool CheckConfig() override;
    void InitializeParams() override;
    TracedCallback<uint32_t, uint32_t, uint16_t, uint32_t, uint32_t, uint16_t, uint16_t> m_traceAuction;
};

} // namespace ns3

#endif /* MARKET_QUEUE_DISC_H */
