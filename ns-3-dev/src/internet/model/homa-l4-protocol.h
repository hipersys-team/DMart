/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Implementation of the Homa transport protocol [1] for ns-3-dev, following
 * the protocol design of the reference ns-3 implementation [2].
 *
 * [1] B. Montazeri, Y. Li, M. Alizadeh, and J. Ousterhout, "Homa: a
 *     receiver-driven low-latency transport protocol using network
 *     priorities", SIGCOMM '18.
 * [2] S. Arslan, https://github.com/serhatarslan-hub/HomaL4Protocol-ns-3
 */

#ifndef HOMA_L4_PROTOCOL_H
#define HOMA_L4_PROTOCOL_H

#include "homa-header.h"
#include "ip-l4-protocol.h"

#include "ns3/data-rate.h"
#include "ns3/event-id.h"
#include "ns3/ipv4-address.h"
#include "ns3/ipv4-header.h"
#include "ns3/nstime.h"
#include "ns3/ptr.h"
#include "ns3/traced-callback.h"

#include <list>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ns3
{

class Node;
class Socket;
class Packet;
class NetDevice;
class Ipv4EndPointDemux;
class Ipv4EndPoint;
class Ipv4Interface;
class Ipv4Route;
class HomaSocket;
class HomaSendScheduler;
class HomaOutboundMsg;
class HomaRecvScheduler;
class HomaInboundMsg;

/**
 * @ingroup internet
 * @defgroup homa HOMA
 *
 * Connectionless, reliable, low-latency message delivery service.
 * Receivers control the flow of data through explicit GRANT packets and
 * assign packet priorities so that the network approximates SRPT
 * (shortest remaining processing time first) scheduling.
 */

/**
 * @ingroup homa
 * @brief Implementation of the Homa transport protocol.
 */
class HomaL4Protocol : public IpL4Protocol
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();
    static const uint8_t PROT_NUMBER; //!< Protocol number of Homa used in IP headers

    /**
     * Cap on the data payload carried per packet. Homa's header (18 B) is
     * smaller than TCP's, so without a cap Homa ships ~2% fewer wire packets
     * per message than the TCP baselines and beats the ideal-FCT lower bound
     * used for normalization. Clamping to the TCP segment size keeps the
     * wire-format accounting identical across all baselines.
     */
    static constexpr uint32_t MAX_PAYLOAD_BYTES = 1436;

    HomaL4Protocol();
    ~HomaL4Protocol() override;

    // Delete copy constructor and assignment operator to avoid misuse
    HomaL4Protocol(const HomaL4Protocol&) = delete;
    HomaL4Protocol& operator=(const HomaL4Protocol&) = delete;

    /**
     * @brief Set node associated with this stack.
     * @param node The corresponding node.
     */
    void SetNode(Ptr<Node> node);
    /**
     * @brief Get the node associated with this stack.
     * @return The corresponding node.
     */
    Ptr<Node> GetNode() const;

    /**
     * @return The MTU of the associated net device in bytes.
     */
    uint32_t GetMtu() const;

    /**
     * @return The BDP of the network in packets (for full utilization).
     */
    uint16_t GetBdp() const;
    /**
     * @return Access-link rate in Mbps (from the bound NetDevice), or 50000 if unset.
     */
    double GetLinkRateMbps() const;

    int GetProtocolNumber() const override;

    /**
     * @return The retransmission timeout of inbound messages.
     */
    Time GetInboundRtxTimeout() const;
    /**
     * @return The retransmission timeout of outbound messages.
     */
    Time GetOutboundRtxTimeout() const;
    /**
     * @return The maximum allowed rtx timeout count per message.
     */
    uint16_t GetMaxNumRtxPerMsg() const;
    /**
     * @return The total number of priority levels used within the network.
     */
    uint8_t GetNumTotalPrioBands() const;
    /**
     * @return The number of priority bands dedicated for unscheduled packets.
     */
    uint8_t GetNumUnschedPrioBands() const;
    /**
     * @return The number of messages to grant concurrently (overcommitment).
     */
    uint8_t GetOvercommitLevel() const;
    /**
     * @return Whether the memory optimizations are enabled.
     */
    bool MemIsOptimized() const;

    /**
     * @brief Create a HomaSocket associated with this protocol instance.
     * @return A smart pointer to the newly allocated HomaSocket.
     */
    Ptr<Socket> CreateSocket();

    /**
     * @brief Allocate an IPv4 Endpoint.
     * @return the Endpoint
     */
    Ipv4EndPoint* Allocate();
    /**
     * @brief Allocate an IPv4 Endpoint.
     * @param address address to use
     * @return the Endpoint
     */
    Ipv4EndPoint* Allocate(Ipv4Address address);
    /**
     * @brief Allocate an IPv4 Endpoint.
     * @param boundNetDevice Bound NetDevice (if any)
     * @param port port to use
     * @return the Endpoint
     */
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice, uint16_t port);
    /**
     * @brief Allocate an IPv4 Endpoint.
     * @param boundNetDevice Bound NetDevice (if any)
     * @param address address to use
     * @param port port to use
     * @return the Endpoint
     */
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice, Ipv4Address address, uint16_t port);
    /**
     * @brief Allocate an IPv4 Endpoint.
     * @param boundNetDevice Bound NetDevice (if any)
     * @param localAddress local address to use
     * @param localPort local port to use
     * @param peerAddress remote address to use
     * @param peerPort remote port to use
     * @return the Endpoint
     */
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice,
                           Ipv4Address localAddress,
                           uint16_t localPort,
                           Ipv4Address peerAddress,
                           uint16_t peerPort);

    /**
     * @brief Remove an IPv4 Endpoint.
     * @param endPoint the end point to remove
     */
    void DeAllocate(Ipv4EndPoint* endPoint);

    /**
     * @brief Send a message via Homa (called by HomaSocket).
     * @param message The message to send
     * @param saddr The source Ipv4Address
     * @param daddr The destination Ipv4Address
     * @param sport The source port number
     * @param dport The destination port number
     */
    void Send(Ptr<Packet> message,
              Ipv4Address saddr,
              Ipv4Address daddr,
              uint16_t sport,
              uint16_t dport);
    /**
     * @brief Send a message via Homa (called by HomaSocket).
     * @param message The message to send
     * @param saddr The source Ipv4Address
     * @param daddr The destination Ipv4Address
     * @param sport The source port number
     * @param dport The destination port number
     * @param route The route requested by the sender
     */
    void Send(Ptr<Packet> message,
              Ipv4Address saddr,
              Ipv4Address daddr,
              uint16_t sport,
              uint16_t dport,
              Ptr<Ipv4Route> route);

    /**
     * @brief Send the selected packet down to the IP layer
     *        (called by the send or receive scheduler).
     * @param packet The packet to send
     * @param saddr The source Ipv4Address
     * @param daddr The destination Ipv4Address
     * @param route The route requested by the sender
     */
    void SendDown(Ptr<Packet> packet,
                  Ipv4Address saddr,
                  Ipv4Address daddr,
                  Ptr<Ipv4Route> route = nullptr);

    /**
     * @brief Calculate the time it will take to drain the current TX queue.
     *
     * Assumes the corresponding node only transmits Homa traffic.
     *
     * @return The time it will take to drain the current TX queue
     */
    Time GetTimeToDrainTxQueue();

    RxStatus Receive(Ptr<Packet> p,
                     const Ipv4Header& header,
                     Ptr<Ipv4Interface> interface) override;
    RxStatus Receive(Ptr<Packet> p,
                     const Ipv6Header& header,
                     Ptr<Ipv6Interface> interface) override;

    /**
     * @brief Forward the reassembled message to the upper layers.
     * @param completeMsg The message that is completely reassembled
     * @param header The IPv4 header associated with the message
     * @param sport The source port of the message
     * @param dport The destination port of the message
     * @param txMsgId The message ID determined by the sender
     * @param incomingInterface The interface from which the message arrived
     */
    void ForwardUp(Ptr<Packet> completeMsg,
                   const Ipv4Header& header,
                   uint16_t sport,
                   uint16_t dport,
                   uint16_t txMsgId,
                   Ptr<Ipv4Interface> incomingInterface);

    void ReceiveIcmp(Ipv4Address icmpSource,
                     uint8_t icmpTtl,
                     uint8_t icmpType,
                     uint8_t icmpCode,
                     uint32_t icmpInfo,
                     Ipv4Address payloadSource,
                     Ipv4Address payloadDestination,
                     const uint8_t payload[8]) override;

    void SetDownTarget(IpL4Protocol::DownTargetCallback cb) override;
    void SetDownTarget6(IpL4Protocol::DownTargetCallback6 cb) override;
    IpL4Protocol::DownTargetCallback GetDownTarget() const override;
    IpL4Protocol::DownTargetCallback6 GetDownTarget6() const override;

    /**
     * @brief Fire the MsgAcked trace. Called by the send scheduler when the
     *        final ACK of an outbound message arrives, i.e. sender-side
     *        completion (the full round trip, unlike MsgFinish which fires
     *        at the receiver).
     */
    typedef void (*MsgAckedTracedCallback)(uint64_t msgSizeBytes,
                                           Ipv4Address saddr,
                                           Ipv4Address daddr,
                                           uint16_t sport,
                                           uint16_t dport,
                                           double minBw);
    void NotifyMsgAcked(uint64_t msgSizeBytes,
                        Ipv4Address saddr,
                        Ipv4Address daddr,
                        uint16_t sport,
                        uint16_t dport,
                        double minBw);

    /**
     * @brief Ensure the send scheduler has a TX event pending. Used by the
     *        outbound rtx timeout after re-queueing packets for blind
     *        retransmission (no control packet will arrive to kick TX).
     */
    void KickSendScheduler();

  protected:
    void DoDispose() override;
    /*
     * Completes the aggregation by setting the node in the Homa stack and
     * linking it to the ipv4 object present in the node along with the
     * socket factory.
     */
    void NotifyNewAggregate() override;

  private:
    Ptr<Node> m_node;               //!< The node this stack is associated with
    Ipv4EndPointDemux* m_endPoints; //!< A list of IPv4 end points

    std::vector<Ptr<HomaSocket>> m_sockets;          //!< List of sockets
    IpL4Protocol::DownTargetCallback m_downTarget;   //!< Callback to send packets over IPv4
    IpL4Protocol::DownTargetCallback6 m_downTarget6; //!< Callback to send packets over IPv6
                                                     //!< (not supported)

    bool m_memIsOptimized; //!< Store only packet sizes (not contents) to save memory

    uint32_t m_mtu; //!< The MTU of the bounded NetDevice
    uint16_t m_bdp; //!< The number of packets required for full utilization (BDP)

    uint8_t m_numTotalPrioBands;   //!< Total number of priority levels used within the network
    uint8_t m_numUnschedPrioBands; //!< Number of priority bands for unscheduled packets
    uint8_t m_overcommitLevel;     //!< Number of messages to grant concurrently

    DataRate m_linkRate;             //!< Data rate of the corresponding net device
    Time m_nextTimeTxQueWillBeEmpty; //!< Time at which all serialized bytes will be drained

    Ptr<HomaSendScheduler> m_sendScheduler; //!< Scheduler that manages HomaOutboundMsg
    Ptr<HomaRecvScheduler> m_recvScheduler; //!< Scheduler that manages HomaInboundMsg

    Time m_inboundRtxTimeout;   //!< Retransmission timeout for inbound messages
    Time m_outboundRtxTimeout;  //!< Retransmission timeout for outbound messages
    uint16_t m_maxNumRtxPerMsg; //!< Maximum allowed rtx timeout count per message

    /// Trace of {msg, srcIp, dstIp, srcPort, dstPort, txMsgId} for messages entering the protocol
    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_msgBeginTrace;
    /// Trace of {msg, srcIp, dstIp, srcPort, dstPort, txMsgId} for fully delivered messages
    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_msgFinishTrace;
    /// Trace of {msgSizeBytes, srcIp, dstIp, srcPort, dstPort, minBw} fired at the SENDER when the
    /// final ACK of an outbound message arrives (sender-side, full round-trip completion)
    TracedCallback<uint64_t, Ipv4Address, Ipv4Address, uint16_t, uint16_t, double> m_msgAckedTrace;
    /// Trace of {pkt, srcIp, dstIp, srcPort, dstPort, txMsgId, pktOffset, prio} for arriving
    /// DATA packets
    TracedCallback<Ptr<const Packet>,
                   Ipv4Address,
                   Ipv4Address,
                   uint16_t,
                   uint16_t,
                   int,
                   uint16_t,
                   uint8_t>
        m_dataRecvTrace;
    /// Trace of {pkt, srcIp, dstIp, srcPort, dstPort, txMsgId, pktOffset, remainingPkts} for
    /// departing DATA packets
    TracedCallback<Ptr<const Packet>,
                   Ipv4Address,
                   Ipv4Address,
                   uint16_t,
                   uint16_t,
                   int,
                   uint16_t,
                   uint16_t>
        m_dataSendTrace;
    /// Trace of {pkt, srcIp, dstIp, srcPort, dstPort, flags, grantOffset, prio} for arriving
    /// control packets
    TracedCallback<Ptr<const Packet>,
                   Ipv4Address,
                   Ipv4Address,
                   uint16_t,
                   uint16_t,
                   uint8_t,
                   uint16_t,
                   uint8_t>
        m_ctrlRecvTrace;
};

/******************************************************************************/

/**
 * @ingroup homa
 * @brief Stores the state for an outbound Homa message.
 */
class HomaOutboundMsg : public Object
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    /**
     * @brief Create a new outbound message.
     * @param message The message from the application
     * @param saddr The source IP address
     * @param daddr The destination IP address
     * @param sport The source port
     * @param dport The destination port
     * @param homa The protocol instance that sends this message
     */
    HomaOutboundMsg(Ptr<Packet> message,
                    Ipv4Address saddr,
                    Ipv4Address daddr,
                    uint16_t sport,
                    uint16_t dport,
                    Ptr<HomaL4Protocol> homa);
    ~HomaOutboundMsg() override;

    /**
     * @brief Set the route requested for this message (nullptr if not source-routed).
     * @param route The corresponding route.
     */
    void SetRoute(Ptr<Ipv4Route> route);
    /**
     * @return The route requested for this message (nullptr if not source-routed).
     */
    Ptr<Ipv4Route> GetRoute() const;

    /**
     * @return The amount of undelivered bytes.
     */
    uint64_t GetRemainingBytes() const;
    /**
     * @return The message size in bytes.
     */
    uint64_t GetMsgSizeBytes() const;
    /**
     * @return The number of packets this message occupies.
     */
    uint16_t GetMsgSizePkts() const;
    /**
     * @return The IPv4 address of the sender.
     */
    Ipv4Address GetSrcAddress() const;
    /**
     * @return The IPv4 address of the receiver.
     */
    Ipv4Address GetDstAddress() const;
    /**
     * @return The port number of the sender.
     */
    uint16_t GetSrcPort() const;
    /**
     * @return The port number of the receiver.
     */
    uint16_t GetDstPort() const;
    /**
     * @return The highest granted packet offset.
     */
    uint16_t GetMaxGrantedIdx() const;
    /**
     * @return Whether this message has expired (to be cleared upon rtx timeouts).
     */
    bool IsExpired() const;

    /**
     * @brief Get the priority for a packet of this message.
     * @param pktOffset The offset of the packet the priority is calculated for
     * @return The priority of this message
     */
    uint8_t GetPrio(uint16_t pktOffset) const;

    /**
     * @return The most recent retransmission event scheduled for this message.
     */
    EventId GetRtxEvent() const;

    /**
     * @brief Determine which packet should be sent next for this message.
     * @param pktOffset The index of the selected packet (output argument)
     * @return Whether a packet was successfully selected
     */
    bool GetNextPktOffset(uint16_t& pktOffset) const;

    /**
     * @brief Remove the next packet from the TX queue of this message.
     * @param pktOffset The offset of the packet which is to be marked as sent
     * @return The packet that is to be sent next from this message
     */
    Ptr<Packet> RemoveNextPktFromTxQ(uint16_t pktOffset);

    /**
     * @brief Update the state per the received GRANT.
     * @param homaHeader The header of the received GRANT
     */
    void HandleGrantOffset(const HomaHeader& homaHeader);
    /**
     * @brief Update the TX queue state per the received RESEND.
     * @param homaHeader The header of the received RESEND
     */
    void HandleResend(const HomaHeader& homaHeader);
    /**
     * @brief Reset the remaining bytes state per the received ACK.
     * @param homaHeader The header of the received ACK
     */
    void HandleAck(const HomaHeader& homaHeader);
    /**
     * @return Min 10us-window bandwidth as a fraction of the access link (same units as TcpMarket).
     */
    double GetMinBw() const;
    /**
     * Recompute remaining from the current grant index. Saturates at 0 if the
     * BDP-in-flight estimate overshoots msgSize (unsigned wrap would make SRPT
     * treat an almost-finished message as ~2^64 bytes).
     */
    void UpdateRemainingFromGrant();

    /**
     * @brief Generate a BUSY packet to the receiver of this message.
     * @param targetTxMsgId The txMsgId of this message
     * @return The generated BUSY packet
     */
    Ptr<Packet> GenerateBusy(uint16_t targetTxMsgId);

    /**
     * @brief Retransmission timeout handler. If the grant index progressed
     *        since the timer was set, simply rearm. Otherwise blindly
     *        re-queue the granted window for retransmission (the receiver
     *        ignores duplicates) up to MaxRtxCnt times before expiring the
     *        message for good.
     * @param lastRtxGrntIdx The m_maxGrantedIdx value as of the time the rtx timer was set
     */
    void ExpireRtxTimeout(uint16_t lastRtxGrntIdx);

    /**
     * @brief Set the retransmission timeout event (armed at admission by the
     *        send scheduler, cancelled in ClearStateForMsg).
     * @param rtxEvent The EventId of the scheduled rtx timeout
     */
    void SetRtxEvent(EventId rtxEvent);

  private:
    Ipv4Address m_saddr;        //!< Source IP address of this message
    Ipv4Address m_daddr;        //!< Destination IP address of this message
    uint16_t m_sport;           //!< Source port of this message
    uint16_t m_dport;           //!< Destination port of this message
    Ptr<Ipv4Route> m_route;     //!< Route of the message determined by the sender socket
    Ptr<HomaL4Protocol> m_homa; //!< The protocol instance that owns this message

    // Only one of the two below is used depending on the memory optimizations
    std::vector<Ptr<Packet>> m_packets; //!< Packet buffer for the message
    std::vector<uint32_t> m_pktSizes;   //!< Optimized buffer that keeps only packet sizes

    /// The sorted queue of pkt offsets to transmit
    std::priority_queue<uint16_t, std::vector<uint16_t>, std::greater<uint16_t>> m_pktTxQ;

    uint64_t m_msgSizeBytes;   //!< Number of bytes this message occupies
    uint32_t m_maxPayloadSize; //!< Number of bytes that fit in a packet excluding headers
    uint64_t m_remainingBytes; //!< Remaining number of bytes that are not delivered yet
    uint16_t m_maxGrantedIdx;  //!< Highest grant offset received so far (default: BDP)

    uint8_t m_prio;           //!< The most recent priority of the message
    bool m_prioSetByReceiver; //!< Whether the receiver has specified a priority yet

    EventId m_rtxEvent;               //!< The EventId of the retransmission timeout
    uint16_t m_numRtxWithoutProgress; //!< Consecutive rtx timeouts without grant progress
    bool m_isExpired;                 //!< Whether this message has expired

    Time m_startTime;        //!< When this outbound message was created
    uint64_t m_winAckBytes;  //!< Bytes delivered since the last 10us bandwidth sample
    double m_prevTimeUs;     //!< FCT time (us) of the last bandwidth sample
    double m_bw;             //!< EWMA of instantaneous share of the access link
    double m_minBw;          //!< Minimum of m_bw over the message lifetime

    void NoteDeliveredBytes(uint64_t bytes);
    void AdvanceBandwidthSamples();
};

/******************************************************************************/

/**
 * @ingroup homa
 * @brief Manages the transmission of all HomaOutboundMsg from HomaL4Protocol.
 *
 * For every new message that arrives from the applications, this class is
 * responsible for sending the data packets as grants are received, always
 * choosing the message with the smallest remaining size (SRPT).
 */
class HomaSendScheduler : public Object
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();
    static const uint16_t MAX_N_MSG; //!< Maximum number of concurrent messages

    /**
     * @brief Create the send scheduler of a Homa protocol instance.
     * @param homaL4Protocol The protocol instance that owns this scheduler
     */
    explicit HomaSendScheduler(Ptr<HomaL4Protocol> homaL4Protocol);
    ~HomaSendScheduler() override;

    /**
     * @brief Accept a new message from the upper layers.
     * @param outMsg The outbound message to be accepted
     * @return The txMsgId allocated for this message (-1 if not scheduled)
     */
    int ScheduleNewMsg(Ptr<HomaOutboundMsg> outMsg);

    /**
     * @brief Determine from which message to send a packet next (SRPT).
     * @param txMsgId The TX msg ID of the selected message (output argument)
     * @return Whether a message was successfully selected
     */
    bool GetNextMsgId(uint16_t& txMsgId);

    /**
     * @brief Get the next "available to send" packet from the selected message.
     * @param txMsgId The ID of the selected message
     * @param p The selected packet (output argument)
     * @return Whether a packet could successfully be selected
     */
    bool GetNextPktOfMsg(uint16_t txMsgId, Ptr<Packet>& p);

    /**
     * @brief Send the next packet down to the IP layer and schedule the next TX.
     */
    void TxDataPacket();

    /**
     * @brief Schedule a TX event if none is pending (used after packets are
     *        re-queued by the outbound rtx timeout, when no control packet
     *        will arrive to trigger transmission).
     */
    void KickTx();

    /**
     * @brief Update the corresponding outbound message per the received control packet.
     * @param ipv4Header The IPv4 header of the received control packet
     * @param homaHeader The Homa header of the received control packet
     */
    void CtrlPktRecvdForOutboundMsg(const Ipv4Header& ipv4Header, const HomaHeader& homaHeader);

    /**
     * @brief Delete the state for a message and free its txMsgId.
     * @param txMsgId The TX msg ID of the message to be cleared
     */
    void ClearStateForMsg(uint16_t txMsgId);

  private:
    Ptr<HomaL4Protocol> m_homa; //!< The protocol instance that owns this scheduler

    EventId m_txEvent; //!< The EventId of the next scheduled transmission

    std::list<uint16_t> m_txMsgIdFreeList; //!< List of free TX msg IDs
    /// Active outbound messages, keyed by txMsgId
    std::unordered_map<uint16_t, Ptr<HomaOutboundMsg>> m_outboundMsgs;
};

/******************************************************************************/

/**
 * @ingroup homa
 * @brief Stores the state for an inbound Homa message.
 */
class HomaInboundMsg : public Object
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    /**
     * @brief Create a new inbound message from its first arriving packet.
     * @param p The first received packet of the message (headers removed)
     * @param ipv4Header The IPv4 header of the received packet
     * @param homaHeader The Homa header of the received packet
     * @param iface The interface from which the packet arrived
     * @param mtuBytes The MTU of the receiving netdevice
     * @param rttPackets The BDP of the network in packets
     * @param memIsOptimized Whether to only store packet sizes
     */
    HomaInboundMsg(Ptr<Packet> p,
                   const Ipv4Header& ipv4Header,
                   const HomaHeader& homaHeader,
                   Ptr<Ipv4Interface> iface,
                   uint32_t mtuBytes,
                   uint16_t rttPackets,
                   bool memIsOptimized);
    ~HomaInboundMsg() override;

    /**
     * @return The amount of bytes not yet received.
     */
    uint64_t GetRemainingBytes() const;
    /**
     * @return The IPv4 address of the sender.
     */
    Ipv4Address GetSrcAddress() const;
    /**
     * @return The IPv4 address of the receiver.
     */
    Ipv4Address GetDstAddress() const;
    /**
     * @return The port number of the sender.
     */
    uint16_t GetSrcPort() const;
    /**
     * @return The port number of the receiver.
     */
    uint16_t GetDstPort() const;
    /**
     * @return The TX msg ID determined by the sender.
     */
    uint16_t GetTxMsgId() const;
    /**
     * @return The IPv4 header associated with the first arrived packet.
     */
    Ipv4Header GetIpv4Header() const;
    /**
     * @return The interface from which the message arrives.
     */
    Ptr<Ipv4Interface> GetIpv4Interface() const;

    /**
     * @brief Set the scheduled retransmission event for this message.
     * @param rtxEvent The retransmission event scheduled by the HomaRecvScheduler
     */
    void SetRtxEvent(EventId rtxEvent);
    /**
     * @return The most recent retransmission event for this message.
     */
    EventId GetRtxEvent() const;

    /**
     * @return The highest grantable packet index so far.
     */
    uint16_t GetMaxGrantableIdx() const;
    /**
     * @return The highest granted packet index so far.
     */
    uint16_t GetMaxGrantedIdx() const;

    /**
     * @brief Set the m_maxGrantableIdx value as of the last rtx timer expiry.
     * @param lastRtxGrntIdx The highest grantable pkt index at the last expiry
     */
    void SetLastRtxGrntIdx(uint16_t lastRtxGrntIdx);
    /**
     * @return The highest grantable pkt index as of the last rtx timer expiry.
     */
    uint16_t GetLastRtxGrntIdx() const;

    /**
     * @return Whether this message has been fully granted.
     */
    bool IsFullyGranted() const;
    /**
     * @return Whether this message has grantable packets that are not granted yet.
     */
    bool IsGrantable() const;
    /**
     * @return Whether this message has been fully received.
     */
    bool IsFullyReceived() const;

    /**
     * @return Whether this message is currently being actively granted.
     */
    bool IsCurrentlyScheduled() const;
    /**
     * @brief Mark this message as actively granted or not.
     * @param currentlyScheduled The new value
     */
    void SetCurrentlyScheduled(bool currentlyScheduled);

    /**
     * @return The number of consecutive rtx timeouts without progress.
     */
    uint16_t GetNumRtxWithoutProgress() const;
    /**
     * @brief Increment the number of rtx timeouts without progress by 1.
     */
    void IncrNumRtxWithoutProgress();
    /**
     * @brief Reset the number of rtx timeouts without progress to 0.
     */
    void ResetNumRtxWithoutProgress();

    /**
     * @return Consecutive rtx ticks with no data progress (see below).
     */
    uint16_t GetNoProgressTicks() const;
    /**
     * @brief Increment the consecutive no-data-progress tick count.
     */
    void IncrNoProgressTicks();
    /**
     * @brief Reset the consecutive no-data-progress tick count (data for
     *        THIS message arrived).
     */
    void ResetNoProgressTicks();

    /**
     * @brief Record the remaining bytes as of this rtx timer expiry.
     * @param remainingBytes The current remaining bytes
     */
    void SetLastRtxRemainingBytes(uint64_t remainingBytes);
    /**
     * @return The remaining bytes as of the last rtx timer expiry.
     */
    uint64_t GetLastRtxRemainingBytes() const;

    /**
     * @brief Insert the received data packet in the buffer and update state.
     * @param p The received data packet
     * @param pktOffset The offset of the received packet within the message
     */
    void ReceiveDataPacket(Ptr<Packet> p, uint16_t pktOffset);

    /**
     * @brief Reassemble the message from its packets.
     * @return The reassembled message
     */
    Ptr<Packet> GetReassembledMsg() const;

    /**
     * @brief Generate a GRANT or an ACK packet with the current message state.
     * @param grantedPrio The priority to grant DATA packets with
     * @param pktTypeFlag The type of the packet (GRANT or ACK)
     * @return The generated GRANT or ACK packet
     */
    Ptr<Packet> GenerateGrantOrAck(uint8_t grantedPrio, uint8_t pktTypeFlag);

    /**
     * @brief Generate a list of RESEND packets upon retransmission timeout.
     * @param maxRsndPktOffset The highest packet index to decide RESENDs up to
     * @param includeTail If false, only re-request HOLES (gaps below the
     *        highest received offset -- real evidence of loss). If true,
     *        also re-request granted-but-missing packets above the highest
     *        received offset (tail repair after prolonged total silence).
     * @return The list of RESEND packets
     */
    std::list<Ptr<Packet>> GenerateResends(uint16_t maxRsndPktOffset, bool includeTail);

  private:
    Ipv4Header m_ipv4Header;    //!< The IPv4 header of the first arrived packet
    Ptr<Ipv4Interface> m_iface; //!< The interface from which the message first came in

    uint16_t m_sport;   //!< Source port of this message
    uint16_t m_dport;   //!< Destination port of this message
    uint16_t m_txMsgId; //!< TX msg ID of the message determined by the sender

    // Only one of the two below is used depending on the memory optimizations
    std::vector<Ptr<Packet>> m_packets; //!< Packet buffer for the message
    std::vector<uint32_t> m_pktSizes;   //!< Optimized buffer that keeps only packet sizes

    std::vector<bool> m_receivedPackets; //!< Which packets have been received

    uint64_t m_remainingBytes;  //!< Remaining number of bytes not received yet
    uint64_t m_msgSizeBytes;    //!< Number of bytes this message occupies
    uint16_t m_msgSizePkts;     //!< Number of packets this message occupies
    uint16_t m_maxGrantableIdx; //!< Highest grant offset determined so far
    uint16_t m_maxGrantedIdx;   //!< Highest grant offset sent so far
    uint8_t m_prio;             //!< The most recent granted priority for this message
    bool m_currentlyScheduled;  //!< Whether this message is being actively granted

    EventId m_rtxEvent;                //!< The EventId of the retransmission timeout
    uint16_t m_lastRtxGrntIdx;         //!< m_maxGrantableIdx as of the last rtx timer expiry
    uint64_t m_lastRtxRemainingBytes;  //!< m_remainingBytes as of the last rtx timer expiry
    uint16_t m_numRtxWithoutProgress;  //!< Number of rtx timeouts without progress
    /**
     * Consecutive rtx ticks without data progress. RESENDs fire only from
     * the SECOND consecutive silent tick: at moderate load, in-flight
     * packets can legitimately be delayed close to a full InbndRtxTimeout
     * by fabric queueing or a sender-side SRPT preemption, and RESENDing
     * the whole granted-but-missing range on the first silent tick makes
     * the sender inject a BDP's worth of duplicates per false alarm.
     */
    uint16_t m_noProgressTicks;
};

/******************************************************************************/

/**
 * @ingroup homa
 * @brief Manages the arrival of all HomaInboundMsg from HomaL4Protocol.
 *
 * For every new message that arrives from the network, this class is
 * responsible for scheduling the messages (SRPT) and sending the GRANT,
 * ACK and RESEND control packets.
 */
class HomaRecvScheduler : public Object
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    /**
     * @brief Create the receive scheduler of a Homa protocol instance.
     * @param homaL4Protocol The protocol instance that owns this scheduler
     */
    explicit HomaRecvScheduler(Ptr<HomaL4Protocol> homaL4Protocol);
    ~HomaRecvScheduler() override;

    /**
     * @brief Notify this scheduler upon arrival of a packet.
     * @param packet The received packet (Homa header removed)
     * @param ipv4Header The IPv4 header of the received packet
     * @param homaHeader The Homa header of the received packet
     * @param interface The interface from which the packet came in
     */
    void ReceivePacket(Ptr<Packet> packet,
                       const Ipv4Header& ipv4Header,
                       const HomaHeader& homaHeader,
                       Ptr<Ipv4Interface> interface);

    /**
     * @brief Notify this scheduler upon arrival of a DATA packet.
     * @param packet The received packet (Homa header removed)
     * @param ipv4Header The IPv4 header of the received packet
     * @param homaHeader The Homa header of the received packet
     * @param interface The interface from which the packet came in
     */
    void ReceiveDataPacket(Ptr<Packet> packet,
                           const Ipv4Header& ipv4Header,
                           const HomaHeader& homaHeader,
                           Ptr<Ipv4Interface> interface);

    /**
     * @brief Find the message of the provided headers among the pending messages.
     * @param ipv4Header The IPv4 header of the received packet
     * @param homaHeader The Homa header of the received packet
     * @param msgIdx The index of the message if it is a pending one (output argument)
     * @return Whether the corresponding inbound message was found
     */
    bool GetInboundMsg(const Ipv4Header& ipv4Header, const HomaHeader& homaHeader, int& msgIdx);

    /**
     * @brief Insert or reorder a message within the pending messages (SRPT order).
     * @param inboundMsg The message that is asked to be scheduled
     * @param msgIdx The index of the message if it is already pending, -1 otherwise
     */
    void ScheduleMsgAtIdx(Ptr<HomaInboundMsg> inboundMsg, int msgIdx);

    /**
     * @brief Reassemble a fully received message and forward it up to the sockets.
     * @param inboundMsg The incoming message that is fully received
     * @param msgIdx The index of the message if it is a pending one, -1 otherwise
     */
    void ForwardUp(Ptr<HomaInboundMsg> inboundMsg, int msgIdx);

    /**
     * @brief Cancel timers and remove the message from the pending list if needed.
     * @param inboundMsg The incoming message that is to be removed
     * @param msgIdx The index of the message if it is a pending one, -1 otherwise
     */
    void ClearStateForMsg(Ptr<HomaInboundMsg> inboundMsg, int msgIdx);

    /**
     * @brief Loop over the active messages and send GRANTs to the grantable ones.
     */
    void SendAppropriateGrants();

    /**
     * @brief Send appropriate RESEND packets for the given inbound message.
     * @param inboundMsg The inbound message whose retransmission timer expires
     * @param maxRsndPktOffset The highest packet index to send RESENDs for
     */
    void ExpireRtxTimeout(Ptr<HomaInboundMsg> inboundMsg, uint16_t maxRsndPktOffset);

    /**
     * @brief Reset the rtx strike counters of every inbound message from
     *        the given sender. Any packet (DATA or BUSY) from a sender
     *        proves the peer is alive; liveness is a property of the peer,
     *        not of one message, so a message parked behind the sender's
     *        own SRPT queue (legitimately receiving nothing while other
     *        messages from the same host flow) must never be struck out.
     * @param senderAddress The sender whose messages are declared alive
     */
    void ResetRtxStrikesForSender(Ipv4Address senderAddress);

  private:
    Ptr<HomaL4Protocol> m_homa; //!< The protocol instance that owns this scheduler

    /**
     * @brief Check whether a sender is currently considered busy.
     *
     * Busy marks EXPIRE after a few InbndRtxTimeouts instead of latching
     * until the next DATA arrival. A latched mark deadlocks: while a
     * sender is marked busy this receiver sends it neither RESENDs nor
     * GRANTs, so if the network goes idle right after the BUSY (end of a
     * traffic wave), no DATA ever arrives to clear the mark and the
     * stalled message freezes until unrelated traffic from that sender
     * shows up -- observed as flows completing exactly one or two
     * inter-wave gaps (~1-2 seconds) late, wrecking the average FCT at
     * moderate loads. With expiry, the receiver resumes probing after a
     * few ms; a genuinely busy sender simply re-latches the mark by
     * answering with a fresh BUSY.
     *
     * @param senderIp The sender's IPv4 address (as a raw uint32)
     * @return true if the sender was marked busy recently
     */
    bool SenderIsBusy(uint32_t senderIp);

    /// Inbound messages sorted by remaining size (SRPT order)
    std::vector<Ptr<HomaInboundMsg>> m_inboundMsgs;
    /// Senders from whom the last received pkt type is BUSY, with the time
    /// of that BUSY (marks expire, see SenderIsBusy())
    std::unordered_map<uint32_t, Time> m_busySenders;
    /**
     * (sender IP, sender port, receiver port, txMsgId) of every message
     * already forwarded up and ACKed. Straggler DATA packets (late
     * duplicates, or a sender's rtx probe after a lost ACK) matching this
     * registry are answered with a fresh ACK instead of re-creating
     * inbound state: such "zombie" state can never complete (the sender
     * has freed the message), yet it sits in the SRPT list pinning an
     * overcommit slot and blocking its sender from being granted for real
     * messages -- observed as elephants at ~9x ideal at moderate load.
     * Keys are never reused within a run (the harness assigns each flow a
     * unique port), so entries are kept for the whole simulation.
     */
    std::set<std::tuple<uint32_t, uint16_t, uint16_t, uint16_t>> m_completedMsgs;
};

} // namespace ns3

#endif /* HOMA_L4_PROTOCOL_H */
