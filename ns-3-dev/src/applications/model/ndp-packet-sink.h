/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * A minimal receiver application for the NDP transport protocol, meant as
 * a drop-in replacement for PacketSink. When the complete flow is received
 * it fires a "FlowStats" trace with the same signature as TcpSocketBase's
 * FlowStats.
 */

#ifndef NDP_PACKET_SINK_H
#define NDP_PACKET_SINK_H

#include "ns3/address.h"
#include "ns3/application.h"
#include "ns3/ptr.h"
#include "ns3/traced-callback.h"

namespace ns3
{

class Socket;

/**
 * \ingroup applications
 * \brief Receives NDP flows and reports flow completion statistics.
 */
class NdpPacketSink : public Application
{
  public:
    static TypeId GetTypeId();

    NdpPacketSink();
    ~NdpPacketSink() override;

    uint16_t m_flowid{0};
    uint16_t m_appid{0};
    uint16_t m_sloid{0};
    uint8_t m_functype{1};
    double m_deadline{0};
    uint32_t m_numhops{4};
    double m_flowStart{0};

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

    void HandleRead(Ptr<Socket> socket);

    Ptr<Socket> m_socket;
    Address m_local;

    TracedCallback<uint16_t, double, double, uint64_t, double, uint16_t, double, uint8_t, uint16_t>
        m_flowStatsTrace;
};

} // namespace ns3

#endif /* NDP_PACKET_SINK_H */
