/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Implementation of the NDP transport protocol for ns-3-dev (see
 * ndp-header.h for the full paper citation), following this tree's Homa/
 * ExpressPass integration pattern (own IpL4Protocol, own send/recv session
 * objects per flow).
 *
 * v1 scope (see the NDP port's design notes/plan): implements the core
 * trim + pull mechanism -- blind full-window burst, per-packet ACK/NACK,
 * a single shared per-receiver-node pull queue and pacer, retransmit-
 * before-new-data on PULL. Deliberately NOT implemented (each a
 * self-contained follow-up, not exercised by the incast validation this
 * was built against): return-to-sender, path-scoreboard failure
 * robustness, and genuine per-packet multipath source-path selection (an
 * N-to-1 incast's bottleneck is the single last hop into the receiver
 * regardless of upstream path diversity, so this isn't load-bearing for
 * that validation).
 *
 * Architecture note: unlike XPassL4Protocol, where each flow's receive
 * session paces its own credits independently, NDP's pull queue is a
 * single, per-receiver-*node* resource shared across all inbound flows
 * (the paper: "A receiver only has one pull queue, shared by all
 * connections for which it is the receiver."). So the pull queue and its
 * pacer live on NdpL4Protocol itself, not on NdpRecvSession.
 */

#ifndef NDP_L4_PROTOCOL_H
#define NDP_L4_PROTOCOL_H

#include "ip-l4-protocol.h"
#include "ndp-header.h"

#include "ns3/data-rate.h"
#include "ns3/event-id.h"
#include "ns3/ipv4-address.h"
#include "ns3/ipv4-header.h"
#include "ns3/nstime.h"
#include "ns3/ptr.h"
#include "ns3/random-variable-stream.h"
#include "ns3/traced-callback.h"

#include <deque>
#include <map>
#include <unordered_map>

namespace ns3
{

class Node;
class Socket;
class Packet;
class NetDevice;
class Ipv4EndPointDemux;
class Ipv4EndPoint;
class Ipv4Interface;
class NdpSocket;
class NdpL4Protocol;
class NdpSendSession;
class NdpRecvSession;

/**
 * @ingroup internet
 * @defgroup ndp NDP
 *
 * Receiver-driven transport built on packet trimming: senders blast a full
 * window blind on flow start, switches trim (not drop) packets that
 * overflow a small data queue, and the receiver paces retransmission/new
 * data requests (PULLs) to match its own link rate.
 */

/**
 * @ingroup ndp
 * @brief Implementation of the NDP transport protocol.
 */
class NdpL4Protocol : public IpL4Protocol
{
  public:
    static TypeId GetTypeId();
    static const uint8_t PROT_NUMBER;

    NdpL4Protocol();
    ~NdpL4Protocol() override;

    NdpL4Protocol(const NdpL4Protocol&) = delete;
    NdpL4Protocol& operator=(const NdpL4Protocol&) = delete;

    void SetNode(Ptr<Node> node);
    Ptr<Node> GetNode() const;

    int GetProtocolNumber() const override;

    uint32_t GetMaxSegmentSize() const;
    uint32_t GetInitialWindowBytes() const;
    uint32_t GetPullWireSize() const;
    DataRate GetReceiverLinkRate() const;
    Time GetRetransmitTimeout() const;
    double SampleJitter() const;

    Ptr<Socket> CreateSocket();

    Ipv4EndPoint* Allocate();
    Ipv4EndPoint* Allocate(Ipv4Address address);
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice, uint16_t port);
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice, Ipv4Address address, uint16_t port);
    Ipv4EndPoint* Allocate(Ptr<NetDevice> boundNetDevice,
                           Ipv4Address localAddress,
                           uint16_t localPort,
                           Ipv4Address peerAddress,
                           uint16_t peerPort);

    void DeAllocate(Ipv4EndPoint* endPoint);

    /**
     * @brief Start a new flow (called by NdpSocket). Allocates a new
     *        NdpSendSession and immediately blasts its initial window --
     *        no handshake, per Section 3.2.
     */
    void Send(Ptr<Packet> message,
              Ipv4Address saddr,
              Ipv4Address daddr,
              uint16_t sport,
              uint16_t dport);

    void SendDown(Ptr<Packet> packet, Ipv4Address saddr, Ipv4Address daddr);

    RxStatus Receive(Ptr<Packet> p, const Ipv4Header& header, Ptr<Ipv4Interface> interface) override;
    RxStatus Receive(Ptr<Packet> p, const Ipv6Header& header, Ptr<Ipv6Interface> interface) override;

    void ForwardUp(Ptr<Packet> completeMsg,
                   const Ipv4Header& header,
                   uint16_t sport,
                   uint16_t dport,
                   uint16_t flowId,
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

    static uint64_t MakeRecvSessionKey(Ipv4Address senderAddr, uint16_t senderPort, uint16_t flowId);

    void ClearSendSession(uint16_t flowId);
    void ClearRecvSession(uint64_t key);

    /**
     * @brief Add a receive session to the shared per-node pull queue,
     *        kicking the pacer if it was idle. Called by a session when it
     *        first accrues owed pull credit; the pacer keeps the session
     *        queued until all its owed pulls have been serviced.
     */
    void EnqueuePull(Ptr<NdpRecvSession> session);

    /**
     * @brief Wire bytes added to each MSS-sized payload by the NDP (21B),
     *        IPv4 (20B), and point-to-point framing (2B) headers; the pull
     *        pacer spaces PULLs by the full wire time of the data packet
     *        each one elicits, so pulls authorize data at exactly (not
     *        slightly above) the receiver's link rate.
     */
    static constexpr uint32_t DATA_WIRE_OVERHEAD = 21 + 20 + 2;

  protected:
    void DoDispose() override;
    void NotifyNewAggregate() override;

  private:
    uint16_t AllocateFlowId();

    /**
     * @brief Self-rescheduling pull pacer: pops one session off the shared
     *        pull queue, tells it to send a PULL, and reschedules itself
     *        after the wire time of one pull packet at the receiver's own
     *        link rate. Idles (schedules nothing) when the queue is empty;
     *        EnqueuePull() re-arms it.
     */
    void PullPacerTick();

    Ptr<Node> m_node;
    Ipv4EndPointDemux* m_endPoints;

    std::vector<Ptr<NdpSocket>> m_sockets;
    IpL4Protocol::DownTargetCallback m_downTarget;
    IpL4Protocol::DownTargetCallback6 m_downTarget6;

    uint32_t m_mtu;

    uint32_t m_initialWindowBytes; //!< Bytes sent blind at flow start before falling back to PULLs
    uint32_t m_pullWireSize;       //!< Nominal PULL/ACK/NACK wire size, for pacing (paper: ~64B)
    DataRate m_receiverLinkRate;   //!< This node's downlink rate, used to pace outgoing PULLs
    Time m_retransmitTimeout;      //!< Fixed per-segment RTO fallback (paper Sec 3.2.4: as low as 1ms)
    double m_minJitter;
    double m_maxJitter;
    Ptr<UniformRandomVariable> m_jitterRng;
    bool m_prioritizePullQueue; //!< If true, service m_pullQueue by fewest bytes remaining (SRPT) instead of FIFO

    uint16_t m_nextFlowId;

    std::unordered_map<uint16_t, Ptr<NdpSendSession>> m_sendSessions;
    std::unordered_map<uint64_t, Ptr<NdpRecvSession>> m_recvSessions;

    std::deque<Ptr<NdpRecvSession>> m_pullQueue; //!< Shared across all inbound flows on this node
    EventId m_pullPacerEvent;

    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_flowBeginTrace;
    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_flowFinishTrace;
};

/******************************************************************************/

/**
 * @ingroup ndp
 * @brief Data-sender-side state for one outbound NDP flow.
 *
 * On Start(), blasts min(totalBytes, InitialWindowBytes) blind, with no
 * handshake. After that, only sends in response to a PULL: retransmits
 * (from NACKs) are sent before new data, matching Section 3.2's "any
 * packets queued for retransmission are sent first, followed by new data."
 */
class NdpSendSession : public Object
{
  public:
    static TypeId GetTypeId();

    NdpSendSession(Ipv4Address saddr,
                   Ipv4Address daddr,
                   uint16_t sport,
                   uint16_t dport,
                   uint16_t flowId,
                   uint32_t totalBytes,
                   Ptr<NdpL4Protocol> ndp);
    ~NdpSendSession() override;

    /**
     * @brief Send the initial window blind (no handshake, no waiting).
     */
    void Start();

    void RecvAck(uint32_t seqNo);
    void RecvNack(uint32_t seqNo);

    /**
     * @brief Handle an arriving PULL: send (pullCounter - lastSeen) data
     *        packets, retransmits first, then new data.
     * @param pullCounter The receiver's running per-flow pull counter
     */
    void RecvPull(uint32_t pullCounter);

    /**
     * @brief Handle a switch's return-to-sender bounce for a trimmed
     *        header the control band couldn't hold either (Sec 3.2.4).
     *        Resends immediately only if there are no other segments
     *        already waiting on a pull -- otherwise queues it like a NACK
     *        -- to avoid the resend itself echoing back into the incast.
     * @param seqNo The byte offset of the segment that was returned
     */
    void RecvReturned(uint32_t seqNo);

    uint16_t GetFlowId() const;
    Ipv4Address GetPeerAddress() const;
    uint16_t GetPeerPort() const;

  private:
    void SendOneNewSegment();
    void SendDataPacket(uint32_t seqNo, uint32_t chunk);

    /**
     * @brief Arm (or rearm) the fixed RTO fallback for one outstanding
     *        segment -- a last-resort backstop for whatever return-to-
     *        sender doesn't catch (e.g. no route back, or the bounce
     *        itself is lost). The paper names this fallback explicitly
     *        (Sec 3.2.4): "any packets resent due to RTO could still reach the
     *        queue that overflowed before the link goes idle."
     */
    void ArmRto(uint32_t seqNo);
    void CancelRto(uint32_t seqNo);
    void HandleRto(uint32_t seqNo);

    /**
     * @brief Per-first-window-segment outcome, for the second half of
     *        Sec 3.2.4's echo-avoidance rule: "...or if all other packets
     *        from the first window were also returned."
     */
    enum class FirstWindowOutcome
    {
        UNKNOWN,  //!< Not yet ACKed, NACKed, or returned
        NORMAL,   //!< ACKed, or NACKed via the ordinary control band
        RETURNED, //!< Bounced directly by a switch's return-to-sender
    };

    /// Mark a first-window segment's outcome, if it is one (no-op otherwise).
    void MarkFirstWindowOutcome(uint32_t seqNo, FirstWindowOutcome outcome);
    /// @return Whether every *other* first-window segment's outcome is RETURNED.
    bool AllOtherFirstWindowPacketsReturned(uint32_t excludeSeqNo) const;

    Ipv4Address m_saddr;
    Ipv4Address m_daddr;
    uint16_t m_sport;
    uint16_t m_dport;
    uint16_t m_flowId;
    Ptr<NdpL4Protocol> m_ndp;

    uint32_t m_totalBytes;
    uint32_t m_nextNewByte;          //!< Next never-yet-sent byte offset
    uint32_t m_lastPullCounterSeen;  //!< For computing the delta on each incoming PULL
    std::deque<uint32_t> m_retransmitQueue; //!< Byte offsets NACKed, pending resend
    std::map<uint32_t, EventId> m_rtoTimers; //!< Byte offsets sent but not yet ACKed/NACKed
    std::map<uint32_t, FirstWindowOutcome> m_firstWindowStatus; //!< Seeded in Start(); see
                                                                //!< AllOtherFirstWindowPacketsReturned()
};

/******************************************************************************/

/**
 * @ingroup ndp
 * @brief Receiver-side reassembly + pull-demand state for one inbound NDP
 *        flow.
 *
 * Registers a pull-queue entry (on the owning NdpL4Protocol) once per
 * arriving header or packet, exactly mirroring Section 3.2's rule; actual
 * PULL pacing/sending is done by the shared per-node pacer, not by this
 * object (contrast with XPassRecvSession, which paces its own credits).
 */
class NdpRecvSession : public Object
{
  public:
    static TypeId GetTypeId();

    NdpRecvSession(Ipv4Address senderAddr,
                   uint16_t senderPort,
                   Ipv4Address receiverAddr,
                   uint16_t receiverPort,
                   uint16_t flowId,
                   uint32_t totalBytes,
                   const Ipv4Header& firstHeader,
                   Ptr<Ipv4Interface> iface,
                   Ptr<NdpL4Protocol> ndp);
    ~NdpRecvSession() override;

    /**
     * @brief Handle an arriving DATA packet (full payload present): ACK
     *        it, reassemble, register a pull-queue entry, and forward up
     *        if the flow is now complete.
     */
    void RecvData(Ptr<Packet> packet, const Ipv4Header& ipv4Header, const NdpHeader& ndpHeader);

    /**
     * @brief Handle an arriving TRIMMED (header-only) packet: NACK it and
     *        register a pull-queue entry. Nothing to reassemble.
     */
    void RecvTrimmed(const Ipv4Header& ipv4Header, const NdpHeader& ndpHeader);

    /**
     * @brief Called by the owning NdpL4Protocol's pull pacer when it's
     *        this session's turn: sends one PULL packet and consumes one
     *        owed pull credit.
     * @return true if this session still has more pulls owed (the pacer
     *         keeps it in the shared pull queue), false otherwise.
     */
    bool ServiceOnePull();

    /**
     * @brief Whether the full message has been received and forwarded up.
     *        The pacer discards queued pull entries of complete sessions
     *        without consuming a pacing slot.
     */
    bool IsComplete() const;

    /**
     * @brief Discard any owed pulls and mark this session as no longer in
     *        the shared pull queue. Called by the pacer when it drops the
     *        entry of a completed session.
     */
    void AbandonQueuedPulls();

    uint16_t GetFlowId() const;

    /**
     * @brief Bytes still outstanding on this inbound flow, used as the
     *        priority key (smaller = higher priority) when the owning
     *        NdpL4Protocol's PrioritizePullQueue attribute is enabled.
     */
    uint32_t GetRemainingBytes() const;

  private:
    void SendAck(uint32_t seqNo);
    void SendNack(uint32_t seqNo);

    /// Emit one PULL packet (advances the per-flow pull counter by one).
    void SendPull();

    /**
     * @brief Register one owed pull on the owning NdpL4Protocol's shared
     *        pull queue. Every DATA or TRIMMED arrival owes exactly one
     *        PULL (Sec 3.2: the pull queue holds one pull per arrived
     *        packet) -- the credit is counted in m_pullsOwed even when the
     *        session already has an entry in the shared queue, so no
     *        credit is ever lost when arrivals outpace the pacer. The
     *        session itself appears in the shared queue at most once
     *        (m_inPullQueue) to keep the queue small; the pacer re-queues
     *        it while owed credit remains.
     */
    void RequestPull();

    /**
     * @brief (Re)arm the pull-keepalive timer. If an incomplete flow sees
     *        no arrivals for a full RetransmitTimeout (e.g. its last PULL
     *        was dropped from a full control band, killing the pull clock
     *        with the RTO already canceled by the NACK), regenerate one
     *        pull credit so the clock restarts. Idle otherwise.
     */
    void ArmRepullTimer();
    void HandleRepullTimeout();

    void TryForwardUp();
    void AdvanceBandwidthSamples();

    Ipv4Address m_senderAddr;
    uint16_t m_senderPort;
    Ipv4Address m_receiverAddr;
    uint16_t m_receiverPort;
    uint16_t m_flowId;
    Ipv4Header m_firstIpv4Header;
    Ptr<Ipv4Interface> m_iface;
    Ptr<NdpL4Protocol> m_ndp;

    uint32_t m_totalBytes;
    uint32_t m_pullCounter; //!< This flow's running pull counter, stamped on outgoing PULLs

    uint32_t m_dataRecvNext;                      //!< Next expected contiguous DATA byte offset
    uint32_t m_uniqueBytesReceived;               //!< Unique DATA bytes received, including buffered out-of-order data
    std::map<uint32_t, Ptr<Packet>> m_recvBuffer; //!< Out-of-order DATA packets, keyed by seqNo
    bool m_forwardedUp;
    uint32_t m_pullsOwed;  //!< Outstanding pull credits (one per DATA/TRIMMED arrival)
    bool m_inPullQueue;    //!< True while this session has an entry in the shared m_pullQueue
    EventId m_repullEvent; //!< Keepalive that regenerates a pull credit on a stalled flow

    uint64_t m_winRecvBytes; //!< Unique DATA bytes received in the current 10us window
    Time m_lastBwSampleTime; //!< Time of the previous bandwidth sample
    double m_bw;             //!< EWMA of the receiver-link share
    double m_minBw;          //!< Minimum bandwidth EWMA over the flow lifetime
};

} // namespace ns3

#endif /* NDP_L4_PROTOCOL_H */
