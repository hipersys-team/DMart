/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef XPASS_SOCKET_FACTORY_H
#define XPASS_SOCKET_FACTORY_H

#include "ns3/ptr.h"
#include "ns3/socket-factory.h"

namespace ns3
{

class Socket;
class XPassL4Protocol;

/**
 * @ingroup socket
 * @ingroup xpass
 *
 * @brief API to create ExpressPass socket instances.
 *
 * Aggregated onto a node by XPassL4Protocol so that applications can create
 * ExpressPass sockets via Socket::CreateSocket(node, XPassSocketFactory::GetTypeId()).
 */
class XPassSocketFactory : public SocketFactory
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    XPassSocketFactory();
    ~XPassSocketFactory() override;

    /**
     * @brief Set the associated ExpressPass L4 protocol.
     * @param xpass the ExpressPass L4 protocol
     */
    void SetXPass(Ptr<XPassL4Protocol> xpass);

    Ptr<Socket> CreateSocket() override;

  protected:
    void DoDispose() override;

  private:
    Ptr<XPassL4Protocol> m_xpass; //!< the associated ExpressPass L4 protocol
};

} // namespace ns3

#endif /* XPASS_SOCKET_FACTORY_H */
