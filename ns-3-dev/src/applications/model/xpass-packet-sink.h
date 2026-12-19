/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * A minimal receiver application for the ExpressPass transport protocol,
 * meant as a drop-in replacement for PacketSink in the market-simulator
 * baselines. When the complete flow is received it fires a "FlowStats"
 * trace with the same signature as TcpSocketBase's FlowStats, so the
 * existing FCT accounting in the scratch files works unchanged.
 */

#ifndef XPASS_PACKET_SINK_H
#define XPASS_PACKET_SINK_H

#include "ns3/address.h"
#include "ns3/application.h"
#include "ns3/ptr.h"
#include "ns3/traced-callback.h"

namespace ns3
{

class Socket;

/**
 * \ingroup applications
 * \brief Receives ExpressPass flows and reports flow completion statistics.
 */
class XPassPacketSink : public Application
{
  public:
    static TypeId GetTypeId();

    XPassPacketSink();
    ~XPassPacketSink() override;

    // Flow metadata mirroring the fields the market-simulator scratch files
    // set on PacketSink / BulkSendApplication.
    uint16_t m_flowid{0};   //!< Flow ID assigned by the traffic generator
    uint16_t m_appid{0};    //!< Application ID assigned by the traffic generator
    uint16_t m_sloid{0};    //!< SLO id from slo_targets.csv (0 = background)
    uint8_t m_functype{1};  //!< Traffic class (0 fair, 1 srpt, 2 deadline, 3 coflow, 4 best-effort)
    double m_deadline{0};   //!< Deadline in microseconds (0 if none)
    uint32_t m_numhops{4};  //!< Number of hops from the source
    double m_flowStart{0};  //!< Time (in seconds) at which the sender application starts

    /**
     * TracedCallback signature matching TcpSocketBase::FlowStatTracedCallback:
     * {flowid, deadline, fct (us), flowsize (bytes), rtt (us), app_id, min_bw, type}
     */
    typedef void (*FlowStatsTracedCallback)(uint16_t flowid,
                                            double deadline,
                                            double fct,
                                            uint64_t flowsize,
                                            double rtt,
                                            uint16_t appId,
                                            double minBw,
                                            uint8_t type,
                                            uint16_t sloid);

  private:
    void StartApplication() override;
    void StopApplication() override;

    /**
     * \brief Called by the socket when a complete flow is delivered.
     * \param socket the receiving socket
     */
    void HandleRead(Ptr<Socket> socket);

    Ptr<Socket> m_socket; //!< The ExpressPass socket
    Address m_local;      //!< The local address:port to bind to

    TracedCallback<uint16_t, double, double, uint64_t, double, uint16_t, double, uint8_t, uint16_t>
        m_flowStatsTrace; //!< Fired once per fully received flow
};

} // namespace ns3

#endif /* XPASS_PACKET_SINK_H */
