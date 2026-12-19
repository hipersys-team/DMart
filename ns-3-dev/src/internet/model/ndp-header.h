/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * NDP transport header, following the packet format described in [1].
 * Ported from the authors' reference htsim implementation's design (no
 * public htsim source was consulted for exact byte layout -- this header
 * carries the fields the paper's protocol description requires).
 *
 * [1] M. Handley, C. Raiciu, A. Agache, A. Voinescu, A. Moore, G. Antichi,
 *     M. Wojcik, "Re-architecting Datacenter Networks and Stacks for Low
 *     Latency and High Performance", SIGCOMM '17.
 *
 * v1 simplification (see the NDP port's design notes): there is no separate
 * SYN flag. The paper uses SYN + a sequence offset purely so that whichever
 * first-RTT packet arrives first can establish connection state, tolerating
 * multipath reordering. Every DATA/TRIMMED packet already carries the flow's
 * total byte count and its own seqNo, which is sufficient for NdpL4Protocol
 * to create a receive session on whichever packet actually arrives first --
 * the same robustness property, without a dedicated flag.
 */

#ifndef NDP_HEADER_H
#define NDP_HEADER_H

#include "ns3/header.h"
#include "ns3/tag.h"

namespace ns3
{

/**
 * @ingroup ndp
 * @brief IP TOS value used to mark control-band packets (ACK, NACK, PULL,
 *        and trimmed-to-header DATA) so NdpQueueDisc can classify them
 *        without parsing the transport header, and so a switch trimming a
 *        DATA packet can move it onto the control band by retagging.
 */
constexpr uint8_t NDP_CONTROL_TOS = 1;

/**
 * @ingroup ndp
 * @brief Packet header for NDP transport packets.
 *
 * Carries the port pair, the sender-chosen flow ID, the packet type flags,
 * the data sequence offset (also used to identify which segment an ACK,
 * NACK, or retransmission refers to), the flow's total byte count (carried
 * on DATA/TRIMMED packets so a receive session can be created from
 * whichever packet arrives first), the pull counter (PULL packets only),
 * and the payload size actually present (zero once a packet is trimmed).
 */
class NdpHeader : public Header
{
  public:
    NdpHeader();
    ~NdpHeader() override;

    static TypeId GetTypeId();
    TypeId GetInstanceTypeId() const override;
    void Print(std::ostream& os) const override;
    uint32_t GetSerializedSize() const override;
    void Serialize(Buffer::Iterator start) const override;
    uint32_t Deserialize(Buffer::Iterator start) override;

    /**
     * @brief NDP packet type flags. TRIMMED is set by a switch on a packet
     *        that arrived flagged DATA but had its payload cut to zero;
     *        the DATA bit is left set so the receiver still knows which
     *        segment was lost, distinguishing a trim from a fresh ACK/NACK.
     */
    enum Flags_t
    {
        DATA = 1,     //!< Data packet, sent blind (first window) or on a PULL
        ACK = 2,      //!< Receiver-issued acknowledgment of a DATA arrival
        NACK = 4,     //!< Receiver-issued retransmission request (a header arrived)
        PULL = 8,     //!< Receiver-issued send authorization (one credit)
        TRIMMED = 16, //!< Set on a DATA packet a switch cut down to header-only
        RETURNED = 32 //!< Set by a switch bouncing a trimmed header straight back to
                      //!< the sender because its own control band overflowed too
                      //!< (Sec 3.2.4's return-to-sender optimization)
    };

    static std::string FlagsToString(uint8_t flags);

    // clang-format off
    void SetSrcPort(uint16_t port);        //!< @param port The source port
    uint16_t GetSrcPort() const;           //!< @return The source port
    void SetDstPort(uint16_t port);        //!< @param port The destination port
    uint16_t GetDstPort() const;           //!< @return The destination port
    void SetFlowId(uint16_t flowId);       //!< @param flowId The sender-chosen flow ID
    uint16_t GetFlowId() const;            //!< @return The sender-chosen flow ID
    void SetFlags(uint8_t flags);          //!< @param flags The packet type flags
    uint8_t GetFlags() const;              //!< @return The packet type flags
    void SetSeqNo(uint32_t seqNo);         //!< @param seqNo Byte offset (DATA/TRIMMED/ACK/NACK)
    uint32_t GetSeqNo() const;             //!< @return Byte offset (DATA/TRIMMED/ACK/NACK)
    void SetTotalBytes(uint32_t bytes);    //!< @param bytes Flow's total size (DATA/TRIMMED)
    uint32_t GetTotalBytes() const;        //!< @return Flow's total size (DATA/TRIMMED)
    void SetPullCounter(uint32_t count);   //!< @param count Running per-flow pull counter (PULL)
    uint32_t GetPullCounter() const;       //!< @return Running per-flow pull counter (PULL)
    void SetPayloadSize(uint16_t size);    //!< @param size Payload bytes actually present
    uint16_t GetPayloadSize() const;       //!< @return Payload bytes actually present
    // clang-format on

  private:
    uint16_t m_srcPort;
    uint16_t m_dstPort;
    uint16_t m_flowId;
    uint8_t m_flags;
    uint32_t m_seqNo;
    uint32_t m_totalBytes;
    uint32_t m_pullCounter;
    uint16_t m_payloadSize;
};

/**
 * @ingroup ndp
 * @brief Carries the receive-side minimum achieved bandwidth (as a fraction
 *        of the receiver's link rate, sampled over ~10us windows) on the
 *        reassembled flow packet, so the packet sink can report a real
 *        min_bw for FlowStats instead of a placeholder.
 */
class NdpMinBwTag : public Tag
{
  public:
    NdpMinBwTag() = default;
    explicit NdpMinBwTag(double minBw);

    static TypeId GetTypeId();
    TypeId GetInstanceTypeId() const override;
    uint32_t GetSerializedSize() const override;
    void Serialize(TagBuffer i) const override;
    void Deserialize(TagBuffer i) override;
    void Print(std::ostream& os) const override;

    double GetMinBw() const;

  private:
    double m_minBw{1.0};
};

} // namespace ns3

#endif /* NDP_HEADER_H */
