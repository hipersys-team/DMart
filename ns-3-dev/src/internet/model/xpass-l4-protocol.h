/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Implementation of the ExpressPass transport protocol [1] for ns-3-dev,
 * ported from the authors' reference ns-2 implementation [2], following the
 * ns-3 integration pattern already used by this tree's Homa port (see
 * homa-l4-protocol.h/.cc).
 *
 * [1] I. Cho, K. Jang, D. Han, "ExpressPass: End-to-End Credit-based
 *     Congestion Control for Datacenter Networks", SIGCOMM '17.
 * [2] https://github.com/kaist-ina/ns2-xpass
 *
 * Architecture note: unlike Homa, whose congestion control is a single
 * SRPT scheduler shared across all of a host's in-flight messages,
 * ExpressPass's congestion control is per-flow and independent (confirmed
 * from the reference: cur_credit_rate_, w_, rtt_, etc. are all members of
 * one XPassAgent instance per sender-receiver pair, with no cross-flow
 * aggregation). So instead of Homa's "one scheduler owns many message
 * objects" shape, every flow gets its own pair of independent session
 * objects: an XPassSendSession (the data-sender role) and an
 * XPassRecvSession (the credit-issuer + data-reassembler role), both owned
 * directly by XPassL4Protocol and keyed by the sender-chosen flow ID
 * (txMsgId).
 */

#ifndef XPASS_L4_PROTOCOL_H
#define XPASS_L4_PROTOCOL_H

#include "ip-l4-protocol.h"
#include "xpass-header.h"

#include "ns3/data-rate.h"
#include "ns3/event-id.h"
#include "ns3/ipv4-address.h"
#include "ns3/ipv4-header.h"
#include "ns3/nstime.h"
#include "ns3/ptr.h"
#include "ns3/random-variable-stream.h"
#include "ns3/traced-callback.h"

#include <map>
#include <unordered_map>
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
class XPassSocket;
class XPassL4Protocol;
class XPassSendSession;
class XPassRecvSession;

/**
 * @ingroup internet
 * @defgroup xpass EXPRESSPASS
 *
 * Connectionless, credit-based congestion control. Senders may only
 * transmit DATA in direct response to a CREDIT issued by the receiver; the
 * receiver paces its credit-issue rate via an end-to-end control loop that
 * infers network congestion from gaps in the credit sequence numbers
 * echoed back on returning DATA packets (no ECN, no credit ACKs).
 */

/**
 * @ingroup xpass
 * @brief Implementation of the ExpressPass transport protocol.
 */
class XPassL4Protocol : public IpL4Protocol
{
  public:
    static TypeId GetTypeId();
    static const uint8_t PROT_NUMBER; //!< Protocol number of ExpressPass used in IP headers

    XPassL4Protocol();
    ~XPassL4Protocol() override;

    XPassL4Protocol(const XPassL4Protocol&) = delete;
    XPassL4Protocol& operator=(const XPassL4Protocol&) = delete;

    void SetNode(Ptr<Node> node);
    Ptr<Node> GetNode() const;

    int GetProtocolNumber() const override;

    // Attribute accessors used by the send/recv sessions.
    DataRate GetMaxCreditRate() const;
    double GetInitialRateAlpha() const;
    double GetWInit() const;
    double GetMinW() const;
    double GetTargetLossScaling() const;
    uint32_t GetCreditPacketSize() const;
    Time GetRetransmitTimeout() const;
    Time GetCreditStopTimeout() const;
    uint32_t GetSmallFlowThresholdBytes() const;
    uint32_t GetMaxSegmentSize() const;
    /**
     * @return A Uniform(MinJitter, MaxJitter) sample, used to jitter the
     *         inter-credit spacing so that many flows don't synchronize.
     */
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
     * @brief Start a new flow (called by XPassSocket). Allocates a new
     *        XPassSendSession, sends the first CREDIT_REQUEST and arms the
     *        sender-side retransmission timer.
     * @param message The message to send (its size is the flow's total bytes)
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
     * @brief Send a fully-formed ExpressPass packet down to the IP layer.
     * @param packet The packet to send (XPassHeader already attached)
     * @param saddr The source Ipv4Address
     * @param daddr The destination Ipv4Address
     */
    void SendDown(Ptr<Packet> packet, Ipv4Address saddr, Ipv4Address daddr);

    RxStatus Receive(Ptr<Packet> p, const Ipv4Header& header, Ptr<Ipv4Interface> interface) override;
    RxStatus Receive(Ptr<Packet> p, const Ipv6Header& header, Ptr<Ipv6Interface> interface) override;

    /**
     * @brief Forward a fully reassembled message to the upper layers.
     * @param completeMsg The message that is completely reassembled
     * @param header The IPv4 header associated with the message
     * @param sport The source port of the message (the data sender's port)
     * @param dport The destination port of the message (this host's port)
     * @param txMsgId The flow ID determined by the sender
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
     * @brief Build the key identifying a receiver-side session. txMsgIds are
     *        chosen independently by each sender (every host's counter starts
     *        at 1), so the sender's address and port must be part of the key
     *        or flows from different senders to the same receiver collide.
     * @param senderAddr The data sender's IPv4 address
     * @param senderPort The data sender's port
     * @param txMsgId The sender-chosen flow ID
     * @return The 64-bit session key (ip:32 | port:16 | txMsgId:16)
     */
    static uint64_t MakeRecvSessionKey(Ipv4Address senderAddr,
                                       uint16_t senderPort,
                                       uint16_t txMsgId);

    /**
     * @brief Erase a completed/aborted send session's state.
     * @param txMsgId The flow ID whose sender-side state should be cleared
     */
    void ClearSendSession(uint16_t txMsgId);
    /**
     * @brief Erase a completed/aborted recv session's state.
     * @param key The session key (see MakeRecvSessionKey) to clear
     */
    void ClearRecvSession(uint64_t key);

    /**
     * @brief Fire the CreditRate trace source. Exposed so XPassRecvSession
     *        can report its rate updates without a direct trace source of
     *        its own (it is a plain Object, not aggregated into the trace
     *        namespace).
     * @param txMsgId The flow ID whose rate was just recomputed
     * @param rateBytesPerSec The new credit rate, in bytes/sec
     */
    void FireCreditRateTrace(uint16_t txMsgId, double rateBytesPerSec);

  protected:
    void DoDispose() override;
    void NotifyNewAggregate() override;

  private:
    /**
     * @brief Allocate a fresh, currently-unused flow ID.
     * @return The allocated flow ID
     */
    uint16_t AllocateTxMsgId();

    Ptr<Node> m_node;
    Ipv4EndPointDemux* m_endPoints;

    std::vector<Ptr<XPassSocket>> m_sockets;
    IpL4Protocol::DownTargetCallback m_downTarget;
    IpL4Protocol::DownTargetCallback6 m_downTarget6;

    uint32_t m_mtu; //!< The MTU of the bounded NetDevice, used to size DATA payloads

    // Attributes; see the reference ns2-xpass credit_feedback_control()
    // and recv_credit_request() for where each of these is used.
    DataRate m_maxCreditRate;         //!< max_credit_rate_ (also the token-bucket ceiling)
    double m_alpha;                   //!< alpha_, initial-rate scaling factor
    double m_wInit;                   //!< w_ initial value (reset at every flow start)
    double m_minW;                    //!< min_w_, floor for w_ after a congestion event
    double m_targetLossScaling;       //!< scales the target loss rate threshold
    uint32_t m_creditPacketSize;      //!< fixed CREDIT packet size in bytes (reference: 84)
    Time m_retransmitTimeout;         //!< retransmit_timeout_, fixed (no backoff)
    Time m_creditStopTimeout;         //!< default_credit_stop_timeout_
    uint32_t m_smallFlowThresholdBytes; //!< threshold below which initial rate is scaled down
    double m_minJitter;               //!< min_jitter_ (fraction of inter-credit interval)
    double m_maxJitter;               //!< max_jitter_ (fraction of inter-credit interval)
    Ptr<UniformRandomVariable> m_jitterRng;

    uint16_t m_nextTxMsgId; //!< Monotonically increasing flow ID counter (wraps around)

    /// Sender-side session state, keyed by flow ID (txMsgId, locally allocated)
    std::unordered_map<uint16_t, Ptr<XPassSendSession>> m_sendSessions;
    /// Receiver-side (credit-issuer) session state, keyed by MakeRecvSessionKey()
    std::unordered_map<uint64_t, Ptr<XPassRecvSession>> m_recvSessions;

    /// Trace of {msg, srcIp, dstIp, srcPort, dstPort, txMsgId} for flows starting
    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_flowBeginTrace;
    /// Trace of {msg, srcIp, dstIp, srcPort, dstPort, txMsgId} for flows completing
    TracedCallback<Ptr<const Packet>, Ipv4Address, Ipv4Address, uint16_t, uint16_t, int>
        m_flowFinishTrace;
    /// Trace of {txMsgId, creditRateBytesPerSec} whenever the credit rate is recomputed
    TracedCallback<uint16_t, double> m_creditRateTrace;
};

/******************************************************************************/

/**
 * @ingroup xpass
 * @brief Data-sender-side state machine for one outbound ExpressPass flow.
 *
 * Mirrors the sender-role half of the reference XPassAgent: sends a
 * CREDIT_REQUEST at flow start, transmits one DATA packet per received
 * CREDIT while bytes remain, sends CREDIT_STOP once done, and implements
 * the confirmed fixed-timeout (no backoff) retransmission/NACK-recovery
 * state machine.
 */
class XPassSendSession : public Object
{
  public:
    static TypeId GetTypeId();

    /**
     * @brief The sender-side state machine, confirmed from the reference
     *        ns2-xpass's handle_sender_retransmit()/recv_nack() dispatch.
     */
    enum State
    {
        CREDIT_REQUEST_SENT, //!< Waiting for the first CREDIT to arrive
        CREDIT_RECEIVING,    //!< Actively sending DATA in response to CREDITs
        CREDIT_STOP_SENT,    //!< All data sent; waiting to confirm CREDIT_STOP was received
        CLOSE_WAIT,          //!< No more CREDITs observed; confirming completion
        CLOSED               //!< Flow fully complete
    };

    XPassSendSession(Ipv4Address saddr,
                     Ipv4Address daddr,
                     uint16_t sport,
                     uint16_t dport,
                     uint16_t txMsgId,
                     uint32_t totalBytes,
                     Ptr<XPassL4Protocol> xpass);
    ~XPassSendSession() override;

    /**
     * @brief Send the first CREDIT_REQUEST and arm the retransmission timer.
     *        Mirrors XPassAgent::advance_bytes().
     */
    void Start();

    /**
     * @brief Handle an arriving CREDIT: send one DATA packet if bytes remain.
     * @param ipv4Header The IPv4 header of the received CREDIT
     * @param xpassHeader The ExpressPass header of the received CREDIT
     */
    void RecvCredit(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader);

    /**
     * @brief Handle an arriving NACK: rewind the send cursor and, if
     *        necessary, restart the CREDIT_REQUEST handshake.
     * @param ipv4Header The IPv4 header of the received NACK
     * @param xpassHeader The ExpressPass header of the received NACK
     */
    void RecvNack(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader);

    /**
     * @brief Fired when the sender-side retransmission timer expires.
     *        Mirrors XPassAgent::handle_sender_retransmit() exactly.
     */
    void ExpireRetransmitTimer();

    uint16_t GetTxMsgId() const;
    State GetState() const;
    Ipv4Address GetPeerAddress() const;
    uint16_t GetPeerPort() const;

  private:
    /**
     * @brief Build and send one DATA packet, echoing the triggering
     *        CREDIT's sequence number and timestamp.
     * @param creditSeq The credit sequence number to echo
     * @param creditSentTime The credit send timestamp (ns) to echo
     */
    void SendDataPacket(uint32_t creditSeq, uint64_t creditSentTime);
    /**
     * @brief Build and send a CREDIT_REQUEST for the current remaining bytes.
     */
    void SendCreditRequest();
    /**
     * @brief Build and send a CREDIT_STOP.
     */
    void SendCreditStop();

    Ipv4Address m_saddr;
    Ipv4Address m_daddr;
    uint16_t m_sport;
    uint16_t m_dport;
    uint16_t m_txMsgId;
    Ptr<XPassL4Protocol> m_xpass;

    uint32_t m_totalBytes;    //!< sendbuffer_ at flow start
    uint32_t m_seqNo;         //!< t_seqno_, next byte offset to send
    State m_state;
    uint32_t m_creditsRecvdSinceStateEntry; //!< credit_recved_

    /**
     * Absolute simulation time (seconds) at which the CREDIT_REQUEST_SENT->
     * CREDIT_RECEIVING transition happened, i.e. when this sender was
     * actually cleared to start moving data -- the exact analogue of
     * TcpSocketBase::m_startTime, stamped at SYN_SENT->ESTABLISHED rather
     * than at SYN. Echoed on every DATA packet via XPassDataStartTag so the
     * receiver can use it as the FCT clock's start instead of the flow's
     * nominal schedule time. Negative until the first CREDIT arrives.
     */
    double m_dataStartSeconds{-1.0};

    EventId m_rtxEvent; //!< sender_retransmit_timer_
};

/******************************************************************************/

/**
 * @ingroup xpass
 * @brief Credit-issuer and data-reassembler state for one inbound
 *        ExpressPass flow.
 *
 * Mirrors the receiver-role half of the reference XPassAgent: runs the
 * self-paced, jittered credit-emission loop, recomputes the credit rate
 * once per RTT via the confirmed credit_feedback_control() formula,
 * infers congestion purely from gaps in the credit sequence numbers
 * echoed back on DATA packets, reassembles the incoming byte stream
 * (tolerating reordering), and issues NACKs on out-of-order arrivals.
 */
class XPassRecvSession : public Object
{
  public:
    static TypeId GetTypeId();

    XPassRecvSession(Ipv4Address senderAddr,
                     uint16_t senderPort,
                     Ipv4Address receiverAddr,
                     uint16_t receiverPort,
                     uint16_t txMsgId,
                     uint32_t totalBytes,
                     const Ipv4Header& firstHeader,
                     Ptr<Ipv4Interface> iface,
                     Ptr<XPassL4Protocol> xpass);
    ~XPassRecvSession() override;

    /**
     * @brief Start issuing credits: sets the initial rate (scaled by flow
     *        size, per the confirmed recv_credit_request() logic), resets
     *        w_ (mirrors init()), and starts the self-rescheduling credit
     *        emission loop.
     */
    void Start();

    /**
     * @brief Handle a DATA packet: update the credit-loss congestion signal,
     *        reassemble the byte stream, and NACK on out-of-order arrival.
     * @param packet The received packet (ExpressPass header already removed)
     * @param ipv4Header The IPv4 header of the received packet
     * @param xpassHeader The ExpressPass header of the received packet
     */
    void RecvData(Ptr<Packet> packet, const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader);

    /**
     * @brief Handle a CREDIT_STOP: mark the sender as done and, once
     *        reassembly is also complete, forward the message up. If data is
     *        still missing (e.g. the tail of the flow was dropped), a NACK is
     *        sent so the sender rewinds and re-requests credits.
     * @param ipv4Header The IPv4 header of the received CREDIT_STOP
     * @param xpassHeader The ExpressPass header of the received CREDIT_STOP
     */
    void RecvCreditStop(const Ipv4Header& ipv4Header, const XPassHeader& xpassHeader);

    /**
     * @brief Resume the credit-emission loop after it was stopped by a
     *        CREDIT_STOP. Called when the sender re-sends a CREDIT_REQUEST
     *        for this session (NACK-triggered rewind after the sender had
     *        already declared itself done); without this the two endpoints
     *        deadlock: the sender waits for credits that the receiver will
     *        never issue again.
     */
    void RestartCredits();

    /**
     * @brief Fired when the receiver-side retransmission timer expires.
     *        Mirrors XPassAgent::handle_receiver_retransmit(): resend a NACK
     *        while still waiting for the gap to be filled.
     */
    void ExpireRetransmitTimer();

    uint16_t GetTxMsgId() const;

  private:
    /**
     * @brief Self-rescheduling credit-emission loop. Sends one CREDIT,
     *        runs CreditFeedbackControl(), and reschedules itself with a
     *        jittered inter-credit gap based on the current rate.
     */
    void EmitCredit();

    /**
     * @brief Recompute m_curCreditRate once per estimated RTT, from the
     *        credit_seq gap accumulated since the last update. Implements
     *        the confirmed credit_feedback_control() formula verbatim.
     */
    void CreditFeedbackControl();

    /**
     * @brief Send a NACK requesting retransmission from m_dataRecvNext.
     */
    void SendNack();

    /**
     * @brief Deliver the reassembled message up to the socket, if both the
     *        CREDIT_STOP has arrived and all bytes have been received.
     *        (This AND condition is a deliberate robustness choice beyond
     *        the reference, which appears to trust CREDIT_STOP receipt
     *        alone as the completion signal -- waiting for both avoids
     *        ever delivering a short/incomplete message to the app.)
     */
    void TryForwardUp();

    Ipv4Address m_senderAddr;
    uint16_t m_senderPort;
    Ipv4Address m_receiverAddr;
    uint16_t m_receiverPort;
    uint16_t m_txMsgId;
    Ipv4Header m_firstIpv4Header;
    Ptr<Ipv4Interface> m_iface;
    Ptr<XPassL4Protocol> m_xpass;

    uint32_t m_totalBytes; //!< sendbuffer_ as declared on the CREDIT_REQUEST

    // Credit-rate congestion control state (credit_feedback_control()).
    double m_curCreditRate;  //!< cur_credit_rate_, in bytes/sec
    double m_w;              //!< w_, the EWMA weight used when increasing the rate
    bool m_canIncreaseW;      //!< can_increase_w_
    uint32_t m_creditTotal;   //!< credit_total_, accumulated since m_lastCreditRateUpdate
    uint32_t m_creditDropped; //!< credit_dropped_, accumulated since m_lastCreditRateUpdate
    Time m_lastCreditRateUpdate;
    double m_rtt; //!< estimated RTT in seconds (see update_rtt note in the .cc)
    /**
     * The sender's m_dataStartSeconds, echoed on every DATA packet via
     * XPassDataStartTag and latched here on first sight. Re-attached to the
     * reassembled message at completion so FCT accounting can start its
     * clock when data actually began flowing, not at the flow's nominal
     * schedule time -- see XPassDataStartTag's doc comment. Negative until
     * the first DATA packet arrives.
     */
    double m_dataStartSeconds{-1.0};

    uint32_t m_creditSeq;       //!< c_seqno_, next credit sequence number to assign
    uint32_t m_creditRecvNext;  //!< c_recv_next_, next expected credit_seq echoed via DATA

    // Data reassembly state (separate from the credit-loss signal above).
    uint32_t m_dataRecvNext;                    //!< next expected DATA byte offset
    std::map<uint32_t, Ptr<Packet>> m_recvBuffer; //!< out-of-order DATA packets, keyed by seqNo
    bool m_waitRetransmission;                   //!< wait_retransmission_
    bool m_creditStopReceived;

    EventId m_creditEvent; //!< self-rescheduling credit emission loop
    EventId m_rtxEvent;    //!< receiver_retransmit_timer_ (NACK resend)
};

} // namespace ns3

#endif /* XPASS_L4_PROTOCOL_H */
