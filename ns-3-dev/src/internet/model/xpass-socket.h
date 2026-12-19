/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef XPASS_SOCKET_H
#define XPASS_SOCKET_H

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
class XPassL4Protocol;

/**
 * @ingroup socket
 * @ingroup xpass
 *
 * @brief A sockets interface to ExpressPass.
 *
 * ExpressPass is message-based, like Homa: each Send()/SendTo() call
 * delivers a complete bulk transfer (one CREDIT_REQUEST worth of bytes)
 * which arrives at the peer socket as a single reassembled packet once the
 * credit-paced data exchange completes. The socket is connectionless;
 * Connect() merely stores the default peer address.
 */
class XPassSocket : public Socket
{
  public:
    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();

    XPassSocket();
    ~XPassSocket() override;

    /**
     * @brief Set the associated node.
     * @param node the node
     */
    void SetNode(Ptr<Node> node);
    /**
     * @brief Set the associated ExpressPass L4 protocol.
     * @param xpass the ExpressPass L4 protocol
     */
    void SetXPass(Ptr<XPassL4Protocol> xpass);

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
    /**
     * @brief Kill this socket by zeroing its attributes (IPv4).
     *
     * Callback configured on m_endPoint, invoked when the endpoint is
     * destroyed.
     */
    void Destroy();

    /**
     * @brief Deallocate m_endPoint.
     */
    void DeallocateEndPoint();

    /**
     * @brief Finish the binding process.
     * @return 0 on success, -1 on failure
     */
    int FinishBind();

    /**
     * @brief Send a message to the default (connected) peer.
     * @param msg the message
     * @return the number of bytes accepted on success, -1 on failure
     */
    int DoSend(Ptr<Packet> msg);
    /**
     * @brief Send a message to a specific destination and port (IPv4).
     * @param msg the message
     * @param daddr destination address
     * @param dport destination port
     * @param tos the Type of Service requested for the message
     * @return the number of bytes accepted on success, -1 on failure
     */
    int DoSendTo(Ptr<Packet> msg, Ipv4Address daddr, uint16_t dport, uint8_t tos);

    /**
     * @brief Called by the XPassL4Protocol when a complete message is received.
     * @param msg the reassembled incoming message
     * @param header the IPv4 header of the first packet of the message
     * @param port the remote port
     * @param incomingInterface the incoming interface
     */
    void ForwardUp(Ptr<Packet> msg,
                   Ipv4Header header,
                   uint16_t port,
                   Ptr<Ipv4Interface> incomingInterface);

    /**
     * @brief Called by the XPassL4Protocol when an ICMP packet is received.
     * @param icmpSource the ICMP source address
     * @param icmpTtl the ICMP Time to Live
     * @param icmpType the ICMP Type
     * @param icmpCode the ICMP Code
     * @param icmpInfo the ICMP Info
     */
    void ForwardIcmp(Ipv4Address icmpSource,
                     uint8_t icmpTtl,
                     uint8_t icmpType,
                     uint8_t icmpCode,
                     uint32_t icmpInfo);

    /**
     * @brief Set the receiving buffer size.
     * @param size the buffer size
     */
    void SetRcvBufSize(uint32_t size);
    /**
     * @brief Get the receiving buffer size.
     * @return the buffer size
     */
    uint32_t GetRcvBufSize() const;

    friend class XPassSocketFactory;

    // Connections to other layers of the TCP/IP stack
    Ipv4EndPoint* m_endPoint;     //!< the IPv4 endpoint
    Ptr<Node> m_node;             //!< the associated node
    Ptr<XPassL4Protocol> m_xpass; //!< the associated ExpressPass L4 protocol
    /// ICMP callback
    Callback<void, Ipv4Address, uint8_t, uint8_t, uint8_t, uint32_t> m_icmpCallback;

    Address m_defaultAddress;                      //!< Default peer address
    uint16_t m_defaultPort;                        //!< Default peer port
    TracedCallback<Ptr<const Packet>> m_dropTrace; //!< Trace for dropped packets

    mutable Socket::SocketErrno m_errno; //!< Socket error code
    bool m_shutdownSend;                 //!< Send no longer allowed
    bool m_shutdownRecv;                 //!< Receive no longer allowed
    bool m_connected;                    //!< Connection established
    bool m_allowBroadcast;               //!< Allow sending broadcast packets

    std::queue<std::pair<Ptr<Packet>, Address>> m_deliveryQueue; //!< Queue of incoming messages
    uint32_t m_rxAvailable; //!< Number of available bytes to be received

    // Socket attributes
    uint32_t m_rcvBufSize; //!< Receive buffer size
};

} // namespace ns3

#endif /* XPASS_SOCKET_H */
