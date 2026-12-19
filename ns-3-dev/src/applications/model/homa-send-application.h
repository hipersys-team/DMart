/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * A minimal sender application for the Homa transport protocol, meant as a
 * drop-in replacement for BulkSendApplication in the market-simulator
 * baselines. It sends MaxBytes as a single Homa message at start time.
 */

#ifndef HOMA_SEND_APPLICATION_H
#define HOMA_SEND_APPLICATION_H

#include "ns3/address.h"
#include "ns3/application.h"
#include "ns3/ipv4-address.h"
#include "ns3/nstime.h"
#include "ns3/ptr.h"
#include "ns3/traced-callback.h"

namespace ns3
{

class Socket;

/**
 * \ingroup applications
 * \brief Sends a single message of MaxBytes over the Homa transport.
 */
class HomaSendApplication : public Application
{
  public:
    static TypeId GetTypeId();

    HomaSendApplication();
    ~HomaSendApplication() override;

    /**
     * \return pointer to the associated socket (0 before the app starts)
     */
    Ptr<Socket> GetSocket() const;

    // Flow metadata mirroring the fields the market-simulator scratch files
    // set on BulkSendApplication. Only used for bookkeeping / statistics.
    uint16_t m_flowid{0};   //!< Flow ID assigned by the traffic generator
    uint16_t m_appid{0};    //!< Application ID assigned by the traffic generator
    uint16_t m_sloid{0};    //!< SLO id from slo_targets.csv (0 = background)
    uint8_t m_functype{1};  //!< Traffic class (0 fair, 1 srpt, 2 deadline, 3 coflow, 4 best-effort)
    double m_deadline{0};   //!< Deadline in microseconds (0 if none)
    uint32_t m_numhops{4};  //!< Number of hops to the destination

    /**
     * Sender-side flow statistics, fired when the final ACK of the message
     * arrives back at the sender (full round-trip completion, matching the
     * TCP baselines' FCT convention). Same signature as
     * TcpSocketBase / HomaPacketSink FlowStats:
     * {flowid, deadline, fct (us), flowsize (bytes), rtt (us), app_id, min_bw, type}
     */
    typedef void (*FlowStatsTracedCallback)(uint16_t flowid,
                                            double deadline,
                                            double fct,
                                            uint64_t flowsize,
                                            double rtt,
                                            uint16_t app_id,
                                            double min_bw,
                                            uint8_t type,
                                            uint16_t sloid);

  private:
    void StartApplication() override;
    void StopApplication() override;

    /**
     * \brief Handler for the HomaL4Protocol "MsgAcked" trace; fires FlowStats
     *        when the ACK belongs to this application's message.
     */
    void HandleMsgAcked(uint64_t msgSizeBytes,
                        Ipv4Address saddr,
                        Ipv4Address daddr,
                        uint16_t sport,
                        uint16_t dport,
                        double minBw);

    Ptr<Socket> m_socket;  //!< The Homa socket
    Address m_peer;        //!< The destination address:port
    uint64_t m_maxBytes;   //!< The size of the message to send in bytes

    Time m_sendStart;         //!< When the message was handed to the Homa layer
    bool m_reported{false};   //!< Whether FlowStats has fired already

    TracedCallback<uint16_t, double, double, uint64_t, double, uint16_t, double, uint8_t, uint16_t>
        m_flowStatsTrace;  //!< Fired once when the message is fully ACKed
};

} // namespace ns3

#endif /* HOMA_SEND_APPLICATION_H */
