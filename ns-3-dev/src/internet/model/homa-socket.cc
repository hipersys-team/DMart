/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "homa-socket.h"

#include "homa-l4-protocol.h"
#include "ipv4-end-point.h"
#include "ipv4-packet-info-tag.h"

#include "ns3/inet-socket-address.h"
#include "ns3/ipv4-header.h"
#include "ns3/ipv4-interface.h"
#include "ns3/ipv4-route.h"
#include "ns3/ipv4-routing-protocol.h"
#include "ns3/ipv4.h"
#include "ns3/log.h"
#include "ns3/node.h"
#include "ns3/trace-source-accessor.h"
#include "ns3/uinteger.h"

#include <limits>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("HomaSocket");

NS_OBJECT_ENSURE_REGISTERED(HomaSocket);

/// Maximum Homa message size
static const uint32_t MAX_IPV4_HOMA_MESSAGE_SIZE = std::numeric_limits<uint32_t>::max();

TypeId
HomaSocket::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::HomaSocket")
            .SetParent<Socket>()
            .SetGroupName("Internet")
            .AddConstructor<HomaSocket>()
            .AddAttribute("RcvBufSize",
                          "HomaSocket maximum receive buffer size (bytes)",
                          UintegerValue(MAX_IPV4_HOMA_MESSAGE_SIZE),
                          MakeUintegerAccessor(&HomaSocket::GetRcvBufSize,
                                               &HomaSocket::SetRcvBufSize),
                          MakeUintegerChecker<uint32_t>())
            .AddAttribute("IcmpCallback",
                          "Callback invoked whenever an icmp error is received on this socket.",
                          CallbackValue(),
                          MakeCallbackAccessor(&HomaSocket::m_icmpCallback),
                          MakeCallbackChecker())
            .AddTraceSource("Drop",
                            "Drop Homa message due to receive buffer overflow",
                            MakeTraceSourceAccessor(&HomaSocket::m_dropTrace),
                            "ns3::Packet::TracedCallback");
    return tid;
}

HomaSocket::HomaSocket()
    : m_endPoint(nullptr),
      m_node(nullptr),
      m_homa(nullptr),
      m_defaultPort(0),
      m_errno(ERROR_NOTERROR),
      m_shutdownSend(false),
      m_shutdownRecv(false),
      m_connected(false),
      m_allowBroadcast(false),
      m_rxAvailable(0)
{
    NS_LOG_FUNCTION(this);
}

HomaSocket::~HomaSocket()
{
    NS_LOG_FUNCTION(this);

    m_node = nullptr;
    /*
     * Note: actually this function is called AFTER HomaSocket::Destroy,
     * so the code below is unnecessary in normal operations.
     */
    if (m_endPoint)
    {
        NS_ASSERT(m_homa);
        /*
         * Note that this piece of code is a bit tricky: when DeAllocate is
         * called, it calls into Ipv4EndPointDemux::DeAllocate which
         * triggers a delete of the associated endpoint which triggers in
         * turn a call to the method HomaSocket::Destroy below which zeroes
         * the m_endPoint field.
         */
        m_homa->DeAllocate(m_endPoint);
        NS_ASSERT(!m_endPoint);
    }
    m_homa = nullptr;
}

void
HomaSocket::SetNode(Ptr<Node> node)
{
    NS_LOG_FUNCTION(this << node);
    m_node = node;
}

void
HomaSocket::SetHoma(Ptr<HomaL4Protocol> homa)
{
    NS_LOG_FUNCTION(this << homa);
    m_homa = homa;
}

Socket::SocketErrno
HomaSocket::GetErrno() const
{
    return m_errno;
}

Socket::SocketType
HomaSocket::GetSocketType() const
{
    return NS3_SOCK_SEQPACKET;
}

Ptr<Node>
HomaSocket::GetNode() const
{
    return m_node;
}

void
HomaSocket::Destroy()
{
    NS_LOG_FUNCTION(this);
    m_endPoint = nullptr;
}

void
HomaSocket::DeallocateEndPoint()
{
    if (m_endPoint)
    {
        m_endPoint->SetDestroyCallback(MakeNullCallback<void>());
        m_homa->DeAllocate(m_endPoint);
        m_endPoint = nullptr;
    }
}

int
HomaSocket::FinishBind()
{
    NS_LOG_FUNCTION(this);
    if (m_endPoint)
    {
        m_endPoint->SetRxCallback(MakeCallback(&HomaSocket::ForwardUp, Ptr<HomaSocket>(this)));
        m_endPoint->SetIcmpCallback(MakeCallback(&HomaSocket::ForwardIcmp, Ptr<HomaSocket>(this)));
        m_endPoint->SetDestroyCallback(MakeCallback(&HomaSocket::Destroy, Ptr<HomaSocket>(this)));
        return 0;
    }
    return -1;
}

int
HomaSocket::Bind()
{
    NS_LOG_FUNCTION(this);
    m_endPoint = m_homa->Allocate();
    if (m_boundnetdevice)
    {
        m_endPoint->BindToNetDevice(m_boundnetdevice);
    }
    return FinishBind();
}

int
HomaSocket::Bind6()
{
    NS_LOG_FUNCTION(this);
    NS_FATAL_ERROR_CONT("HomaSocket currently doesn't support IPv6. Use IPv4 instead.");
    return -1;
}

int
HomaSocket::Bind(const Address& address)
{
    NS_LOG_FUNCTION(this << address);

    if (InetSocketAddress::IsMatchingType(address))
    {
        NS_ASSERT_MSG(!m_endPoint, "Endpoint already allocated.");

        InetSocketAddress transport = InetSocketAddress::ConvertFrom(address);
        Ipv4Address ipv4 = transport.GetIpv4();
        uint16_t port = transport.GetPort();
        if (ipv4 == Ipv4Address::GetAny() && port == 0)
        {
            m_endPoint = m_homa->Allocate();
        }
        else if (ipv4 == Ipv4Address::GetAny() && port != 0)
        {
            m_endPoint = m_homa->Allocate(GetBoundNetDevice(), port);
        }
        else if (ipv4 != Ipv4Address::GetAny() && port == 0)
        {
            m_endPoint = m_homa->Allocate(ipv4);
        }
        else if (ipv4 != Ipv4Address::GetAny() && port != 0)
        {
            m_endPoint = m_homa->Allocate(GetBoundNetDevice(), ipv4, port);
        }
        if (!m_endPoint)
        {
            m_errno = port ? ERROR_ADDRINUSE : ERROR_ADDRNOTAVAIL;
            return -1;
        }
        if (m_boundnetdevice)
        {
            m_endPoint->BindToNetDevice(m_boundnetdevice);
        }
    }
    else
    {
        NS_LOG_ERROR("Not IsMatchingType");
        m_errno = ERROR_INVAL;
        return -1;
    }

    return FinishBind();
}

int
HomaSocket::ShutdownSend()
{
    NS_LOG_FUNCTION(this);
    m_shutdownSend = true;
    return 0;
}

int
HomaSocket::ShutdownRecv()
{
    NS_LOG_FUNCTION(this);
    m_shutdownRecv = true;
    if (m_endPoint)
    {
        m_endPoint->SetRxEnabled(false);
    }
    return 0;
}

int
HomaSocket::Close()
{
    NS_LOG_FUNCTION(this);
    if (m_shutdownRecv && m_shutdownSend)
    {
        m_errno = Socket::ERROR_BADF;
        return -1;
    }
    m_shutdownRecv = true;
    m_shutdownSend = true;
    DeallocateEndPoint();
    return 0;
}

int
HomaSocket::Connect(const Address& address)
{
    NS_LOG_FUNCTION(this << address);
    if (InetSocketAddress::IsMatchingType(address))
    {
        InetSocketAddress transport = InetSocketAddress::ConvertFrom(address);
        m_defaultAddress = Address(transport.GetIpv4());
        m_defaultPort = transport.GetPort();
        m_connected = true;
        NotifyConnectionSucceeded();
    }
    else
    {
        NotifyConnectionFailed();
        return -1;
    }

    return 0;
}

int
HomaSocket::Listen()
{
    m_errno = Socket::ERROR_OPNOTSUPP;
    return -1;
}

uint32_t
HomaSocket::GetTxAvailable() const
{
    // No finite send buffer is modelled
    return MAX_IPV4_HOMA_MESSAGE_SIZE;
}

int
HomaSocket::Send(Ptr<Packet> msg, uint32_t flags)
{
    NS_LOG_FUNCTION(this << msg);

    if (!m_connected)
    {
        m_errno = ERROR_NOTCONN;
        return -1;
    }

    return DoSend(msg);
}

int
HomaSocket::DoSend(Ptr<Packet> msg)
{
    NS_LOG_FUNCTION(this << msg);
    if (!m_endPoint && Ipv4Address::IsMatchingType(m_defaultAddress))
    {
        if (Bind() == -1)
        {
            NS_ASSERT(!m_endPoint);
            return -1;
        }
        NS_ASSERT(m_endPoint);
    }
    if (m_shutdownSend)
    {
        m_errno = ERROR_SHUTDOWN;
        return -1;
    }

    if (Ipv4Address::IsMatchingType(m_defaultAddress))
    {
        return DoSendTo(msg, Ipv4Address::ConvertFrom(m_defaultAddress), m_defaultPort, GetIpTos());
    }

    m_errno = ERROR_AFNOSUPPORT;
    return -1;
}

int
HomaSocket::SendTo(Ptr<Packet> msg, uint32_t flags, const Address& address)
{
    NS_LOG_FUNCTION(this << msg << address);
    if (InetSocketAddress::IsMatchingType(address))
    {
        InetSocketAddress transport = InetSocketAddress::ConvertFrom(address);
        Ipv4Address ipv4 = transport.GetIpv4();
        uint16_t port = transport.GetPort();
        return DoSendTo(msg, ipv4, port, GetIpTos());
    }
    return -1;
}

int
HomaSocket::DoSendTo(Ptr<Packet> msg, Ipv4Address dest, uint16_t port, uint8_t tos)
{
    NS_LOG_FUNCTION(this << msg << dest << port << (uint16_t)tos);
    if (m_boundnetdevice)
    {
        NS_LOG_LOGIC("Bound interface number " << m_boundnetdevice->GetIfIndex());
    }
    if (!m_endPoint)
    {
        if (Bind() == -1)
        {
            NS_ASSERT(!m_endPoint);
            return -1;
        }
        NS_ASSERT(m_endPoint);
    }
    if (m_shutdownSend)
    {
        m_errno = ERROR_SHUTDOWN;
        return -1;
    }

    if (msg->GetSize() > GetTxAvailable())
    {
        m_errno = ERROR_MSGSIZE;
        return -1;
    }

    /*
     * Note: the TOS of the individual Homa packets is set by the send
     * scheduler per the receiver-granted priority. A user-requested TOS on
     * the socket is tagged onto the message here only so that priority-aware
     * devices between the socket and HomaL4Protocol could observe it; the
     * priority in the network is controlled by Homa itself.
     */
    if (tos)
    {
        SocketIpTosTag ipTosTag;
        ipTosTag.SetTos(tos);
        msg->ReplacePacketTag(ipTosTag);
    }

    Ptr<Ipv4> ipv4 = m_node->GetObject<Ipv4>();

    if (dest.IsBroadcast())
    {
        NS_LOG_ERROR("ERROR: HomaSocket does not support broadcast messages.");
        m_errno = ERROR_OPNOTSUPP;
        return -1;
    }
    else if (m_endPoint->GetLocalAddress() != Ipv4Address::GetAny())
    {
        m_homa->Send(msg->Copy(),
                     m_endPoint->GetLocalAddress(),
                     dest,
                     m_endPoint->GetLocalPort(),
                     port,
                     nullptr);
        NotifyDataSent(msg->GetSize());
        NotifySend(GetTxAvailable());
        return msg->GetSize();
    }
    else if (ipv4->GetRoutingProtocol())
    {
        Ipv4Header header;
        header.SetDestination(dest);
        header.SetProtocol(HomaL4Protocol::PROT_NUMBER);
        Socket::SocketErrno errno_;
        Ptr<Ipv4Route> route;
        Ptr<NetDevice> oif = m_boundnetdevice; // non-zero if bound to a specific device
        route = ipv4->GetRoutingProtocol()->RouteOutput(msg, header, oif, errno_);
        if (route)
        {
            NS_LOG_LOGIC("Route exists");

            header.SetSource(route->GetSource());
            m_homa->Send(msg->Copy(),
                         header.GetSource(),
                         header.GetDestination(),
                         m_endPoint->GetLocalPort(),
                         port,
                         route);
            NotifyDataSent(msg->GetSize());
            return msg->GetSize();
        }
        else
        {
            NS_LOG_LOGIC("No route to destination");
            NS_LOG_ERROR(errno_);
            m_errno = errno_;
            return -1;
        }
    }
    else
    {
        NS_LOG_ERROR("ERROR_NOROUTETOHOST");
        m_errno = ERROR_NOROUTETOHOST;
        return -1;
    }

    return 0;
}

uint32_t
HomaSocket::GetRxAvailable() const
{
    // This state is maintained separately to avoid walking the queue
    // every time this is called
    return m_rxAvailable;
}

Ptr<Packet>
HomaSocket::Recv(uint32_t maxSize, uint32_t flags)
{
    NS_LOG_FUNCTION(this << maxSize << flags);

    Address fromAddress;
    return RecvFrom(maxSize, flags, fromAddress);
}

Ptr<Packet>
HomaSocket::RecvFrom(uint32_t maxSize, uint32_t flags, Address& fromAddress)
{
    NS_LOG_FUNCTION(this << maxSize << flags);

    if (m_deliveryQueue.empty())
    {
        m_errno = ERROR_AGAIN;
        return nullptr;
    }
    Ptr<Packet> msg = m_deliveryQueue.front().first;
    fromAddress = m_deliveryQueue.front().second;

    if (msg->GetSize() <= maxSize)
    {
        m_deliveryQueue.pop();
        m_rxAvailable -= msg->GetSize();
    }
    else
    {
        msg = nullptr;
    }
    return msg;
}

int
HomaSocket::GetSockName(Address& address) const
{
    NS_LOG_FUNCTION(this);
    if (m_endPoint)
    {
        address = InetSocketAddress(m_endPoint->GetLocalAddress(), m_endPoint->GetLocalPort());
    }
    else
    {
        // It is possible to call this method on a socket without a name,
        // in which case behavior is unspecified
        address = InetSocketAddress(Ipv4Address::GetZero(), 0);
    }
    return 0;
}

int
HomaSocket::GetPeerName(Address& address) const
{
    NS_LOG_FUNCTION(this << address);

    if (!m_connected)
    {
        m_errno = ERROR_NOTCONN;
        return -1;
    }

    if (Ipv4Address::IsMatchingType(m_defaultAddress))
    {
        Ipv4Address addr = Ipv4Address::ConvertFrom(m_defaultAddress);
        address = InetSocketAddress(addr, m_defaultPort);
    }
    else
    {
        NS_ASSERT_MSG(false, "unexpected address type");
    }

    return 0;
}

void
HomaSocket::BindToNetDevice(Ptr<NetDevice> netdevice)
{
    NS_LOG_FUNCTION(netdevice);

    Socket::BindToNetDevice(netdevice); // Includes sanity check
    if (m_endPoint)
    {
        m_endPoint->BindToNetDevice(netdevice);
    }
}

void
HomaSocket::ForwardUp(Ptr<Packet> msg,
                      Ipv4Header header,
                      uint16_t port,
                      Ptr<Ipv4Interface> incomingInterface)
{
    NS_LOG_FUNCTION(this << msg << header << port);

    if (m_shutdownRecv)
    {
        return;
    }

    if (IsRecvPktInfo())
    {
        Ipv4PacketInfoTag tag;
        msg->RemovePacketTag(tag);
        tag.SetRecvIf(incomingInterface->GetDevice()->GetIfIndex());
        msg->AddPacketTag(tag);
    }

    if (IsIpRecvTos())
    {
        SocketIpTosTag ipTosTag;
        ipTosTag.SetTos(header.GetTos());
        msg->ReplacePacketTag(ipTosTag);
    }

    if (IsIpRecvTtl())
    {
        SocketIpTtlTag ipTtlTag;
        ipTtlTag.SetTtl(header.GetTtl());
        msg->AddPacketTag(ipTtlTag);
    }

    // In case the message still has a priority tag attached, remove it
    SocketPriorityTag priorityTag;
    msg->RemovePacketTag(priorityTag);

    if ((m_rxAvailable + msg->GetSize()) <= m_rcvBufSize)
    {
        Address address = InetSocketAddress(header.GetSource(), port);
        m_deliveryQueue.emplace(msg, address);
        m_rxAvailable += msg->GetSize();
        NotifyDataRecv();
    }
    else
    {
        // In general this case should not occur unless the receiving
        // application reads data from this socket slowly in comparison
        // to the arrival rate.
        NS_LOG_WARN("No receive buffer space available. Drop.");
        m_dropTrace(msg);
    }
}

void
HomaSocket::ForwardIcmp(Ipv4Address icmpSource,
                        uint8_t icmpTtl,
                        uint8_t icmpType,
                        uint8_t icmpCode,
                        uint32_t icmpInfo)
{
    NS_LOG_FUNCTION(this << icmpSource << (uint32_t)icmpTtl << (uint32_t)icmpType
                         << (uint32_t)icmpCode << icmpInfo);
    if (!m_icmpCallback.IsNull())
    {
        m_icmpCallback(icmpSource, icmpTtl, icmpType, icmpCode, icmpInfo);
    }
}

void
HomaSocket::SetRcvBufSize(uint32_t size)
{
    m_rcvBufSize = size;
}

uint32_t
HomaSocket::GetRcvBufSize() const
{
    return m_rcvBufSize;
}

bool
HomaSocket::SetAllowBroadcast(bool allowBroadcast)
{
    m_allowBroadcast = allowBroadcast;
    return true;
}

bool
HomaSocket::GetAllowBroadcast() const
{
    return m_allowBroadcast;
}

} // namespace ns3
