/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef HOMA_SOCKET_FACTORY_H
#define HOMA_SOCKET_FACTORY_H

#include "ns3/ptr.h"
#include "ns3/socket-factory.h"

namespace ns3
{

class Socket;
class HomaL4Protocol;

/**
 * @ingroup socket
 * @ingroup homa
 *
 * @brief API to create Homa socket instances.
 *
 * Aggregated onto a node by HomaL4Protocol so that applications can create
 * Homa sockets via Socket::CreateSocket(node, HomaSocketFactory::GetTypeId()).
 */
class HomaSocketFactory : public SocketFactory
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    HomaSocketFactory();
    ~HomaSocketFactory() override;

    /**
     * @brief Set the associated Homa L4 protocol.
     * @param homa the Homa L4 protocol
     */
    void SetHoma(Ptr<HomaL4Protocol> homa);

    Ptr<Socket> CreateSocket() override;

  protected:
    void DoDispose() override;

  private:
    Ptr<HomaL4Protocol> m_homa; //!< the associated Homa L4 protocol
};

} // namespace ns3

#endif /* HOMA_SOCKET_FACTORY_H */
