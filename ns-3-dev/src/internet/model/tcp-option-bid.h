/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

/**
 * TcpOptionBid: 14-byte TCP option carrying DMart auction state end to end. Layout:
 * kind, len=14, bid(u32), price(u16, written by switches; field named DataReq for
 * historical reasons), flowid(u16), appid(u16), flags(u8), hops(u8). flags low nibble:
 * WIN=1 (still winning at every hop so far), PROBE=2 (zero-length bid probe), GREY=4
 * (sender lost the previous auction), USH=8 (ultra-short flow, may bypass the auction);
 * high nibble = grey hop (first hop at which to re-enter the auction). hops: low nibble
 * = current hop, high nibble = hop at which the packet was marked LOSE. Switches rewrite
 * bid/price/flags/hops in flight; receivers echo the option back in ACKs so the sender
 * sees the auction outcome.
 */

#ifndef TCP_OPTION_BID_H
#define TCP_OPTION_BID_H

#include "tcp-option.h"

namespace ns3
{

/**
 * @ingroup tcp
 *
 * Defines a new TCP option setting for bid
 */

class TcpOptionBid : public TcpOption
{
  public:
    TcpOptionBid();
    ~TcpOptionBid() override;

    enum AuctionFlags_t
    {
        LOS = 0, //!< Lost the auction (no flags set)
        WIN = 1,  //!< Currently winning at every hop traversed so far
        PROBE = 2,  //!< Zero-length bid probe
        GREY = 4,  //!< Sender lost the previous auction
        USH = 8  //!< Ultra-short flow: may bypass the auction
	// Upper four bits: grey hop (first hop at which to re-enter the auction)
        //RES3 = 16, //!< Ack
        //RES4 = 32, //!< Urgent
        //RES5 = 64, //!< ECE
        //RES6 = 128 //!< CWR
    };

    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();
    TypeId GetInstanceTypeId() const override;

    void Print(std::ostream& os) const override;
    void Serialize(Buffer::Iterator start) const override;
    uint32_t Deserialize(Buffer::Iterator start) override;

    uint8_t GetKind() const override;
    uint32_t GetSerializedSize() const override;

    /**
     * @brief Get the bid stored in the Option
     * @return the bid
     */
    uint32_t GetBid() const;
    /**
     * @brief Get the datareq stored in the Option
     * @return the datareq
     */
    uint16_t GetDataReq() const;
    /**
     * @brief Get the flowid stored in the Option
     * @return the flowid
     */
    uint16_t GetFlowId() const;
    uint16_t GetAppId() const;
    /**
     * @brief Get the auction flag stored in the Option
     * @return the auctionflag
     */
    uint8_t GetAuctionFlag() const;
    /**
     * @brief Set the bid stored in the Option
     * @param bid 
     */
    void SetBid(uint32_t bid);
    /**
     * @brief Set the datareq stored in the Option
     * @param bid 
     */
    void SetDataReq(uint16_t datareq);
    /**
     * @brief Set the flowid stored in the Option
     * @param flowid
     */
    void SetFlowId(uint16_t fid);
    void SetAppId(uint16_t aid);
    /**
     * @brief Set the auctionflags stored in the Option
     * @param auctionflag
     */
    void SetAuctionFlag(uint8_t flag);

    /** @brief Advance local hop counter (mutable option only; updates lower nibble only). */
    uint8_t IncrementCurrHop();
    /**
     * @brief Next hop index for this router without mutating the option (use with Ptr<const TcpOptionBid>).
     */
    uint8_t PeekNextCurrHop() const;
    void SetCurrHop(uint8_t hop);
    uint8_t GetCurrHop() const;
    void SetLoseHop(uint8_t hop);
    uint8_t GetLoseHop() const;
    uint8_t GetGreyHop() const;
    void SetGreyHop(uint8_t hop);

  protected:
    uint32_t m_bid{0}; 		//!< Bid in abstract market units
    uint16_t m_datareq{0}; 	//!< Clearing price written by switches (historical field name) 
    uint16_t m_flowid{50}; 	//!< Flow id
    uint16_t m_appid{100}; 	//!< App id
    uint8_t m_auctionflag{1}; 	//!< Auction flags
    uint8_t m_hop_data{0}; 	//!< current hop number and lost hop number
};

} // namespace ns3

#endif /* TCP_OPTION_BID_H */
