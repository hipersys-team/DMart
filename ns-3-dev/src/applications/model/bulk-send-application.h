/*
 * Copyright (c) 2010 Georgia Institute of Technology
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: George F. Riley <riley@ece.gatech.edu>
 */

#ifndef BULK_SEND_APPLICATION_H
#define BULK_SEND_APPLICATION_H

#include "seq-ts-size-header.h"
#include "source-application.h"
#include "ns3/coflow-bid-predictor.h"

#include "ns3/event-id.h"
#include "ns3/ptr.h"
#include "ns3/traced-callback.h"
#include <vector>

namespace ns3
{

class Socket;
class TcpHeader;
class TcpSocketBase;

/**
 * The objective a flow pursues in the DMart market. It selects the bidding
 * policy the sender uses in every per-link auction (docs/USING_DMART.md).
 * The numeric values are the flow-type codes the TCP stack and the policy
 * tables have always used.
 */
enum DmartObjective : uint8_t
{
    DMART_MIN_BANDWIDTH = 0, //!< keep at least a share of the link (fair_bid_strategy table)
    DMART_LATENCY = 1,       //!< finish fast, SRPT-like (srpt_bid_strategy table)
    DMART_DEADLINE = 2,      //!< finish before Deadline (dl_bid_strategy table)
    DMART_COFLOW = 3,        //!< one of several flows that complete together (AppId = coflow id)
    DMART_BEST_EFFORT = 4,   //!< no objective: constant low bid
    DMART_UNSET = 255        //!< not chosen; a DMart sender refuses to start
};

/**
 * @ingroup applications
 * @defgroup bulksend BulkSendApplication
 *
 * This traffic generator simply sends data
 * as fast as possible up to MaxBytes or until
 * the application is stopped (if MaxBytes is
 * zero). Once the lower layer send buffer is
 * filled, it waits until space is free to
 * send more data, essentially keeping a
 * constant flow of data. Only SOCK_STREAM
 * and SOCK_SEQPACKET sockets are supported.
 * For example, TCP sockets can be used, but
 * UDP sockets can not be used.
 */

/**
 * @ingroup bulksend
 *
 * @brief Send as much traffic as possible, trying to fill the bandwidth.
 *
 * This traffic generator simply sends data
 * as fast as possible up to MaxBytes or until
 * the application is stopped (if MaxBytes is
 * zero). Once the lower layer send buffer is
 * filled, it waits until space is free to
 * send more data, essentially keeping a
 * constant flow of data. Only SOCK_STREAM
 * and SOCK_SEQPACKET sockets are supported.
 * For example, TCP sockets can be used, but
 * UDP sockets can not be used.
 *
 * If the attribute "EnableSeqTsSizeHeader" is enabled, the application will
 * use some bytes of the payload to store an header with a sequence number,
 * a timestamp, and the size of the packet sent. Support for extracting
 * statistics from this header have been added to \c ns3::PacketSink
 * (enable its "EnableSeqTsSizeHeader" attribute), or users may extract
 * the header via trace sources.
 */
class BulkSendApplication : public SourceApplication
{
  public:
    uint16_t m_flowid;         		//!< Flow ID
    uint16_t m_appid;          		//!< App ID
    uint16_t m_sloid{0};          		//!< SLO ID
    uint32_t m_app_priority;
    uint32_t m_allow_register{0};       //!< If 1, allow RegisterBid() in TcpSocketBase
    std::vector<uint32_t> m_valuation;	//!< Per flow utility value ($)
    std::vector<double> m_metric;	//!< Per flow utility metric
    double m_flowBudget{0};		//!< Per-flow market budget ($); 0 = socket default
    uint8_t m_flowtype{DMART_UNSET};	//!< Objective code (DmartObjective); drives the bidding policy
    uint8_t m_functype{DMART_UNSET};	//!< Same code, kept for the per-flow statistics trace
    double m_deadline{0};			//!< Deadline in microseconds
    uint32_t m_numhops{2};
    Ptr<CoflowBidPredictor> m_coflow_bidder;
    uint32_t m_xsrc{0};
    uint32_t m_xdst{0};


    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    BulkSendApplication();
    ~BulkSendApplication() override;

    /**
     * @brief Set the upper bound for the total number of bytes to send.
     *
     * Once this bound is reached, no more application bytes are sent. If the
     * application is stopped during the simulation and restarted, the
     * total number of bytes sent is not reset; however, the maxBytes
     * bound is still effective and the application will continue sending
     * up to maxBytes. The value zero for maxBytes means that
     * there is no upper bound; i.e. data is sent until the application
     * or simulation is stopped.
     *
     * @param maxBytes the upper bound of bytes to send
     */
    void SetMaxBytes(uint64_t maxBytes);

    /** Set the flow's DMart objective (also settable through the "Objective" attribute). */
    void SetObjective(DmartObjective objective);
    /** @return the flow's DMart objective. */
    DmartObjective GetObjective() const;

    /**
     * @brief Get the socket this application is attached to.
     * @return pointer to associated socket
     */
    Ptr<Socket> GetSocket() const;
    void StartNow();
  protected:
    void DoDispose() override;

  private:
    void DoInitialize() override;
    void StartApplication() override;
    void StopApplication() override;
    /** Re-emits the socket's FlowStats trace so it can be hooked on the application
     *  (Config path NodeList - ApplicationList - $ns3::BulkSendApplication - FlowStats) before Run(). */
    void ForwardFlowStats(uint16_t fid, double deadline, double fct, uint64_t bytes, double hops,
                          uint16_t appid, double minbw, uint8_t objective, uint16_t sloid);
    TracedCallback<uint16_t, double, double, uint64_t, double, uint16_t, double, uint8_t, uint16_t> m_flowStatsTrace;

    /**
     * @brief Send data until the L4 transmission buffer is full.
     * @param from From address
     * @param to To address
     */
    void SendData(const Address& from, const Address& to);

    Ptr<Socket> m_socket;                //!< Associated socket
    bool m_connected;                    //!< True if connected
    uint32_t m_sendSize;                 //!< Size of data to send each time
    uint64_t m_maxBytes;                 //!< Limit total number of bytes sent
    uint64_t m_totBytes;                 //!< Total bytes sent so far
    TypeId m_tid;                        //!< The type of protocol to use.
    uint32_t m_seq{0};                   //!< Sequence
    Ptr<Packet> m_unsentPacket;          //!< Variable to cache unsent packet
    bool m_enableSeqTsSizeHeader{false}; //!< Enable or disable the SeqTsSizeHeader


    /// Traced Callback: sent packets
    TracedCallback<Ptr<const Packet>> m_txTrace;

    /// Traced Callback: retransmitted packets
    TracedCallback<Ptr<const Packet>,
                   const TcpHeader&,
                   const Address&,
                   const Address&,
                   Ptr<const TcpSocketBase>>
        m_retransmissionTrace;

    /// Callback for tracing the packet Tx events, includes source, destination,  the packet sent,
    /// and header
    TracedCallback<Ptr<const Packet>, const Address&, const Address&, const SeqTsSizeHeader&>
        m_txTraceWithSeqTsSize;
    



  private:
    /**
     * @brief Connection Succeeded (called by Socket through a callback)
     * @param socket the connected socket
     */
    void ConnectionSucceeded(Ptr<Socket> socket);
    /**
     * @brief Connection Failed (called by Socket through a callback)
     * @param socket the connected socket
     */
    void ConnectionFailed(Ptr<Socket> socket);
    /**
     * @brief Send more data as soon as some has been transmitted.
     *
     * Used in socket's SetSendCallback - params are forced by it.
     *
     * @param socket socket to use
     * @param unused actually unused
     */
    void DataSend(Ptr<Socket> socket, uint32_t unused);

    /**
     *  @brief Packet retransmitted (called by TcpSocketBase sockets via callback)
     *  @param p the retransmitted packet
     *  @param header the TCP header
     *  @param localAddr the local address
     *  @param peerAddr the peer address
     *  @param socket the socket that retransmitted the packet
     */
    void PacketRetransmitted(Ptr<const Packet> p,
                             const TcpHeader& header,
                             const Address& localAddr,
                             const Address& peerAddr,
                             Ptr<const TcpSocketBase> socket);
};

} // namespace ns3

#endif /* BULK_SEND_APPLICATION_H */
