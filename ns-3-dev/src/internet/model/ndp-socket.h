/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef NDP_SOCKET_H
#define NDP_SOCKET_H

#include "ns3/callback.h"
#include "ns3/ipv4-address.h"
#include "ns3/ptr.h"
#include "ns3/socket.h"
#include "ns3/traced-callback.h"

#include <queue>
#include <utility>

namespace ns3
{

class Node;
class Packet;
class Ipv4EndPoint;
class Ipv4Interface;
class Ipv4Header;
class NdpL4Protocol;

/**
 * @ingroup socket
 * @ingroup ndp
 *
 * @brief A sockets interface to NDP.
 *
 * NDP is message-based, like Homa/ExpressPass: each Send()/SendTo() call
 * delivers a complete bulk transfer, which arrives at the peer socket as a
 * single reassembled packet once the trim/pull-driven exchange completes.
 * The socket is connectionless; Connect() merely stores the default peer
 * address.
 */
class NdpSocket : public Socket
{
  public:
    static TypeId GetTypeId();

    NdpSocket();
    ~NdpSocket() override;

    void SetNode(Ptr<Node> node);
    void SetNdp(Ptr<NdpL4Protocol> ndp);

    Socket::SocketErrno GetErrno() const override;
    Socket::SocketType GetSocketType() const override;
    Ptr<Node> GetNode() const override;

    int Bind() override;
    int Bind6() override; // IPv6 is not supported
    int Bind(const Address& address) override;

    int ShutdownSend() override;
    int ShutdownRecv() override;

    int Close() override;

    int Connect(const Address& address) override;
    int Listen() override;

    uint32_t GetTxAvailable() const override;
    int Send(Ptr<Packet> p, uint32_t flags) override;
    int SendTo(Ptr<Packet> p, uint32_t flags, const Address& address) override;

    uint32_t GetRxAvailable() const override;
    Ptr<Packet> Recv(uint32_t maxSize, uint32_t flags) override;
    Ptr<Packet> RecvFrom(uint32_t maxSize, uint32_t flags, Address& fromAddress) override;

    int GetSockName(Address& address) const override;
    int GetPeerName(Address& address) const override;

    void BindToNetDevice(Ptr<NetDevice> netdevice) override;

    bool SetAllowBroadcast(bool allowBroadcast) override;
    bool GetAllowBroadcast() const override;

  private:
    void Destroy();
    void DeallocateEndPoint();
    int FinishBind();

    int DoSend(Ptr<Packet> msg);
    int DoSendTo(Ptr<Packet> msg, Ipv4Address daddr, uint16_t dport, uint8_t tos);

    void ForwardUp(Ptr<Packet> msg,
                   Ipv4Header header,
                   uint16_t port,
                   Ptr<Ipv4Interface> incomingInterface);

    void ForwardIcmp(Ipv4Address icmpSource,
                     uint8_t icmpTtl,
                     uint8_t icmpType,
                     uint8_t icmpCode,
                     uint32_t icmpInfo);

    void SetRcvBufSize(uint32_t size);
    uint32_t GetRcvBufSize() const;

    friend class NdpSocketFactory;

    Ipv4EndPoint* m_endPoint;
    Ptr<Node> m_node;
    Ptr<NdpL4Protocol> m_ndp;
    Callback<void, Ipv4Address, uint8_t, uint8_t, uint8_t, uint32_t> m_icmpCallback;

    Address m_defaultAddress;
    uint16_t m_defaultPort;
    TracedCallback<Ptr<const Packet>> m_dropTrace;

    mutable Socket::SocketErrno m_errno;
    bool m_shutdownSend;
    bool m_shutdownRecv;
    bool m_connected;
    bool m_allowBroadcast;

    std::queue<std::pair<Ptr<Packet>, Address>> m_deliveryQueue;
    uint32_t m_rxAvailable;

    uint32_t m_rcvBufSize;
};

} // namespace ns3

#endif /* NDP_SOCKET_H */
