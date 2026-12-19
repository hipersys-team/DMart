/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "ndp-queue-disc.h"

#include "ipv4-queue-disc-item.h"
#include "ipv4-route.h"
#include "ipv4-routing-protocol.h"
#include "ndp-header.h"
#include "ndp-l4-protocol.h"

#include "ns3/drop-tail-queue.h"
#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/socket.h"
#include "ns3/uinteger.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("NdpQueueDisc");

/******************************************************************************/

NS_OBJECT_ENSURE_REGISTERED(NdpDataQueue);

TypeId
NdpDataQueue::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpDataQueue")
            .SetParent<Queue<QueueDiscItem>>()
            .SetGroupName("Internet")
            .AddConstructor<NdpDataQueue>()
            .AddAttribute("MaxSize",
                          "The max queue size",
                          QueueSizeValue(QueueSize("100p")),
                          MakeQueueSizeAccessor(&QueueBase::SetMaxSize, &QueueBase::GetMaxSize),
                          MakeQueueSizeChecker());
    return tid;
}

NdpDataQueue::NdpDataQueue()
{
}

NdpDataQueue::~NdpDataQueue()
{
}

bool
NdpDataQueue::Enqueue(Ptr<QueueDiscItem> item)
{
    return DoEnqueue(GetContainer().end(), item);
}

Ptr<QueueDiscItem>
NdpDataQueue::Dequeue()
{
    return DoDequeue(GetContainer().begin());
}

Ptr<QueueDiscItem>
NdpDataQueue::Remove()
{
    return DoRemove(GetContainer().begin());
}

Ptr<const QueueDiscItem>
NdpDataQueue::Peek() const
{
    return DoPeek(GetContainer().begin());
}

Ptr<QueueDiscItem>
NdpDataQueue::DequeueBack()
{
    if (GetContainer().empty())
    {
        return nullptr;
    }
    return DoDequeue(std::prev(GetContainer().end()));
}

/******************************************************************************/

NS_OBJECT_ENSURE_REGISTERED(NdpQueueDisc);

TypeId
NdpQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::NdpQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("Internet")
            .AddConstructor<NdpQueueDisc>()
            .AddAttribute("DataMaxPackets",
                          "Capacity of the DATA band, in packets (paper default: 8, "
                          "sized so a trim's retransmission can arrive before the "
                          "queue it overflowed has drained -- see Fig. 3).",
                          UintegerValue(8),
                          MakeUintegerAccessor(&NdpQueueDisc::m_dataMaxPackets),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("ControlMaxPackets",
                          "Capacity of the CONTROL band (ACK/NACK/PULL/trimmed headers), "
                          "in packets, shared across direct control arrivals and "
                          "relocated trimmed-tail headers (paper Sec 3.2.4: ~1125).",
                          UintegerValue(200),
                          MakeUintegerAccessor(&NdpQueueDisc::m_controlMaxPackets),
                          MakeUintegerChecker<uint32_t>(1))
            .AddAttribute("WrrRatio",
                          "Control-band packets serviced per data-band packet when both "
                          "bands are contending (paper default: 10).",
                          UintegerValue(10),
                          MakeUintegerAccessor(&NdpQueueDisc::m_wrrRatio),
                          MakeUintegerChecker<uint32_t>(1));
    return tid;
}

NdpQueueDisc::NdpQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::NO_LIMITS),
      m_controlServicedSinceData(0),
      m_trimCount(0),
      m_returnToSenderCount(0),
      m_trulyLostCount(0)
{
    NS_LOG_FUNCTION(this);
    m_coinFlip = CreateObject<UniformRandomVariable>();
}

NdpQueueDisc::~NdpQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

uint32_t
NdpQueueDisc::GetTrimCount() const
{
    return m_trimCount;
}

void
NdpQueueDisc::SetSwitchIpv4(Ptr<Ipv4> ipv4)
{
    m_switchIpv4 = ipv4;
}

uint32_t
NdpQueueDisc::GetReturnToSenderCount() const
{
    return m_returnToSenderCount;
}

uint32_t
NdpQueueDisc::GetTrulyLostCount() const
{
    return m_trulyLostCount;
}

void
NdpQueueDisc::ReturnToSender(Ptr<QueueDiscItem> item)
{
    m_returnToSenderCount++;

    if (!m_switchIpv4)
    {
        m_trulyLostCount++;
        NS_LOG_WARN("Header lost: control band full and return-to-sender not configured "
                    "(call SetSwitchIpv4() to enable it)");
        return;
    }

    Ptr<Ipv4QueueDiscItem> ipItem = DynamicCast<Ipv4QueueDiscItem>(item);
    Ipv4Header origHeader = ipItem->GetHeader();
    Ipv4Address originalSender = origHeader.GetSource();
    Ipv4Address originalReceiver = origHeader.GetDestination();

    Ptr<Packet> pkt = item->GetPacket();
    NdpHeader h;
    pkt->RemoveHeader(h);
    h.SetFlags(h.GetFlags() | NdpHeader::RETURNED);
    uint16_t srcPort = h.GetSrcPort();
    h.SetSrcPort(h.GetDstPort());
    h.SetDstPort(srcPort);
    pkt->AddHeader(h);

    Ipv4Header routeQuery;
    routeQuery.SetDestination(originalSender);
    Socket::SocketErrno errno_;
    Ptr<Ipv4Route> route =
        m_switchIpv4->GetRoutingProtocol()->RouteOutput(pkt, routeQuery, nullptr, errno_);
    if (!route)
    {
        m_trulyLostCount++;
        NS_LOG_WARN("Header lost: no route back to the original sender for return-to-sender");
        return;
    }

    SocketIpTosTag tosTag;
    tosTag.SetTos(NDP_CONTROL_TOS);
    pkt->ReplacePacketTag(tosTag);

    // Sec 3.2.4: "swap the sender and receiver's addresses" -- spoof the
    // original receiver as the source so NdpSendSession::GetPeerAddress()
    // still matches at the far end, even though this packet physically
    // originates from the switch, not the receiver.
    m_switchIpv4->Send(pkt, originalReceiver, originalSender, NdpL4Protocol::PROT_NUMBER, route);
}

void
NdpQueueDisc::TrimInPlace(Ptr<QueueDiscItem> item) const
{
    Ptr<Packet> pkt = item->GetPacket();
    NdpHeader h;
    pkt->RemoveHeader(h);
    h.SetFlags(h.GetFlags() | NdpHeader::TRIMMED);
    h.SetPayloadSize(0);
    pkt->RemoveAtEnd(pkt->GetSize());
    pkt->AddHeader(h);

    // Retag the wire IP header to the control TOS so every DOWNSTREAM
    // NdpQueueDisc also classifies this header into its (prioritized)
    // control band -- ndp-header.h: "a switch trimming a DATA packet can
    // move it onto the control band by retagging". Without this, a header
    // trimmed at the spine rides the next leaf's DATA band behind up to
    // DataMaxPackets full-size packets, delaying the NACK it triggers.
    auto ipv4Item = DynamicCast<Ipv4QueueDiscItem>(item);
    if (ipv4Item)
    {
        ipv4Item->GetHeader().SetTos(NDP_CONTROL_TOS);
    }
}

uint32_t
NdpQueueDisc::GetControlOccupancy() const
{
    return GetInternalQueue(CONTROL_BAND)->GetNPackets() +
           static_cast<uint32_t>(m_trimmedTailQueue.size());
}

bool
NdpQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
    NS_LOG_FUNCTION(this << item);

    // Accounting note: see the class doc comment. Every path below calls
    // exactly one of {real Enqueue(), DropBeforeEnqueue()} on `item` at
    // its *original* size, matching what QueueDisc::Enqueue() already
    // recorded as "received" for this call, before any trimming happens.

    uint8_t tos = 0;
    auto ipv4Item = DynamicCast<Ipv4QueueDiscItem>(item);
    if (ipv4Item)
    {
        tos = ipv4Item->GetHeader().GetTos();
    }

    if (tos == NDP_CONTROL_TOS)
    {
        // Direct ACK/NACK/PULL arrival: size never changes, so the real
        // internal queue's own MaxSize enforcement and auto-wired
        // PacketEnqueued/DropBeforeEnqueue handle this call's accounting
        // entirely on their own.
        return GetInternalQueue(CONTROL_BAND)->Enqueue(item);
    }

    // DATA band: never tail-drops. If full, trim either the arriving
    // packet or the packet at the tail of the data band (50/50), per
    // Sec 3.1, to break up phase effects.
    if (m_dataQueuePtr->GetNPackets() < m_dataMaxPackets)
    {
        return m_dataQueuePtr->Enqueue(item);
    }

    bool trimTail = m_coinFlip->GetValue(0.0, 1.0) < 0.5;
    if (trimTail)
    {
        // The new item is admitted to the data band untrimmed -- that is
        // this call's own, complete outcome (received == enqueued, exact
        // size match). The old tail was already counted as enqueued once,
        // back when *it* first arrived; relocating it to the control band
        // now is an internal reshuffle, not a new arrival, so it must not
        // touch QueueDisc's per-call stats a second time -- hence the
        // side-channel m_trimmedTailQueue instead of a second real
        // Enqueue() call.
        Ptr<QueueDiscItem> tail = m_dataQueuePtr->DequeueBack();
        bool admitted = m_dataQueuePtr->Enqueue(item);
        NS_ASSERT_MSG(admitted, "data band must have room right after DequeueBack");

        TrimInPlace(tail);
        m_trimCount++;
        if (GetControlOccupancy() < m_controlMaxPackets)
        {
            m_trimmedTailQueue.push_back(tail);
        }
        else
        {
            // Control band also full: Sec 3.2.4's return-to-sender,
            // rather than silently losing it.
            ReturnToSender(tail);
        }
        return true;
    }

    // The new item itself is the one trimmed. Try to admit it to the real
    // control band *at its original size* first -- if that succeeds, the
    // auto-wired trace already recorded the original size, matching
    // "received" exactly; only then do we shrink it in place. If the
    // control band is full, its own overflow handling has already called
    // DropBeforeEnqueue(item) for us via the same auto-wiring (using
    // item's true size, matching "received" exactly) -- that already
    // satisfies this call's own accounting, so trying return-to-sender
    // afterward on the same (already-rejected, still locally-owned) item
    // doesn't touch QueueDisc's stats a second time.
    bool admitted = GetInternalQueue(CONTROL_BAND)->Enqueue(item);
    if (!admitted)
    {
        TrimInPlace(item);
        m_trimCount++;
        ReturnToSender(item);
        return false;
    }
    TrimInPlace(item);
    m_trimCount++;
    return true;
}

Ptr<QueueDiscItem>
NdpQueueDisc::DequeueControl()
{
    if (!m_trimmedTailQueue.empty())
    {
        Ptr<QueueDiscItem> item = m_trimmedTailQueue.front();
        m_trimmedTailQueue.pop_front();
        return item; // bypassed stats going in; bypass going out too, consistently
    }
    return GetInternalQueue(CONTROL_BAND)->Dequeue();
}

Ptr<QueueDiscItem>
NdpQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);

    bool dataEmpty = m_dataQueuePtr->GetNPackets() == 0;
    bool controlEmpty = GetControlOccupancy() == 0;

    if (dataEmpty && controlEmpty)
    {
        return nullptr;
    }
    if (dataEmpty)
    {
        return DequeueControl();
    }
    if (controlEmpty)
    {
        m_controlServicedSinceData = 0;
        return m_dataQueuePtr->Dequeue();
    }

    // Both non-empty: weighted round robin, m_wrrRatio control packets per
    // one data packet.
    if (m_controlServicedSinceData < m_wrrRatio)
    {
        m_controlServicedSinceData++;
        return DequeueControl();
    }

    m_controlServicedSinceData = 0;
    return m_dataQueuePtr->Dequeue();
}

Ptr<const QueueDiscItem>
NdpQueueDisc::DoPeek()
{
    NS_LOG_FUNCTION(this);

    // Approximate: doesn't respect WRR ordering exactly, matching how
    // XPassQueueDisc's DoPeek is only used by callers checking "is
    // anything queued at all".
    if (m_dataQueuePtr->GetNPackets() > 0)
    {
        return m_dataQueuePtr->Peek();
    }
    if (!m_trimmedTailQueue.empty())
    {
        return m_trimmedTailQueue.front();
    }
    return GetInternalQueue(CONTROL_BAND)->Peek();
}

bool
NdpQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("NdpQueueDisc cannot have classes");
        return false;
    }
    if (GetNPacketFilters() != 0)
    {
        NS_LOG_ERROR("NdpQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        ObjectFactory factory;

        factory.SetTypeId("ns3::NdpDataQueue");
        factory.Set("MaxSize", QueueSizeValue(QueueSize(std::to_string(m_dataMaxPackets) + "p")));
        AddInternalQueue(factory.Create<InternalQueue>());

        factory.SetTypeId("ns3::DropTailQueue<QueueDiscItem>");
        factory.Set("MaxSize",
                    QueueSizeValue(QueueSize(std::to_string(m_controlMaxPackets) + "p")));
        AddInternalQueue(factory.Create<InternalQueue>());
    }

    if (GetNInternalQueues() != 2)
    {
        NS_LOG_ERROR("NdpQueueDisc needs exactly 2 internal queues (data, control)");
        return false;
    }

    return true;
}

void
NdpQueueDisc::InitializeParams()
{
    NS_LOG_FUNCTION(this);
    m_controlServicedSinceData = 0;
    m_dataQueuePtr = DynamicCast<NdpDataQueue>(GetInternalQueue(DATA_BAND));
    NS_ASSERT_MSG(m_dataQueuePtr, "DATA_BAND internal queue must be an NdpDataQueue");
}

} // namespace ns3
