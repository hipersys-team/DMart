/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * A minimal sender application for the NDP transport protocol, meant as a
 * drop-in replacement for BulkSendApplication. Sends MaxBytes as a single
 * NDP flow at start time.
 */

#ifndef NDP_SEND_APPLICATION_H
#define NDP_SEND_APPLICATION_H

#include "ns3/address.h"
#include "ns3/application.h"
#include "ns3/ptr.h"

namespace ns3
{

class Socket;

/**
 * \ingroup applications
 * \brief Sends a single flow of MaxBytes over the NDP transport.
 */
class NdpSendApplication : public Application
{
  public:
    static TypeId GetTypeId();

    NdpSendApplication();
    ~NdpSendApplication() override;

    Ptr<Socket> GetSocket() const;

    uint16_t m_flowid{0};
    uint16_t m_appid{0};
    uint16_t m_sloid{0};
    uint8_t m_functype{1};
    double m_deadline{0};
    uint32_t m_numhops{4};

  private:
    void StartApplication() override;
    void StopApplication() override;

    Ptr<Socket> m_socket;
    Address m_peer;
    uint64_t m_maxBytes;
};

} // namespace ns3

#endif /* NDP_SEND_APPLICATION_H */
