/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef NDP_SOCKET_FACTORY_H
#define NDP_SOCKET_FACTORY_H

#include "ns3/ptr.h"
#include "ns3/socket-factory.h"

namespace ns3
{

class Socket;
class NdpL4Protocol;

/**
 * @ingroup socket
 * @ingroup ndp
 *
 * @brief API to create NDP socket instances.
 *
 * Aggregated onto a node by NdpL4Protocol so that applications can create
 * NDP sockets via Socket::CreateSocket(node, NdpSocketFactory::GetTypeId()).
 */
class NdpSocketFactory : public SocketFactory
{
  public:
    static TypeId GetTypeId();

    NdpSocketFactory();
    ~NdpSocketFactory() override;

    /**
     * @brief Set the associated NDP L4 protocol.
     * @param ndp the NDP L4 protocol
     */
    void SetNdp(Ptr<NdpL4Protocol> ndp);

    Ptr<Socket> CreateSocket() override;

  protected:
    void DoDispose() override;

  private:
    Ptr<NdpL4Protocol> m_ndp; //!< the associated NDP L4 protocol
};

} // namespace ns3

#endif /* NDP_SOCKET_FACTORY_H */
