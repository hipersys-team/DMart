/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * A minimal sender application for the ExpressPass transport protocol,
 * meant as a drop-in replacement for BulkSendApplication in the
 * market-simulator baselines. It sends MaxBytes as a single ExpressPass
 * flow at start time (one CREDIT_REQUEST worth of bytes).
 */

#ifndef XPASS_SEND_APPLICATION_H
#define XPASS_SEND_APPLICATION_H

#include "ns3/address.h"
#include "ns3/application.h"
#include "ns3/ptr.h"

namespace ns3
{

class Socket;

/**
 * \ingroup applications
 * \brief Sends a single flow of MaxBytes over the ExpressPass transport.
 */
class XPassSendApplication : public Application
{
  public:
    static TypeId GetTypeId();

    XPassSendApplication();
    ~XPassSendApplication() override;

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

  private:
    void StartApplication() override;
    void StopApplication() override;

    Ptr<Socket> m_socket; //!< The ExpressPass socket
    Address m_peer;       //!< The destination address:port
    uint64_t m_maxBytes;  //!< The size of the flow to send in bytes
};

} // namespace ns3

#endif /* XPASS_SEND_APPLICATION_H */
