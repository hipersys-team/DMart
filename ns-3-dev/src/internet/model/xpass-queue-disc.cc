/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "xpass-queue-disc.h"

#include "ipv4-queue-disc-item.h"
#include "xpass-header.h"

#include "ns3/drop-tail-queue.h"
#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/simulator.h"
#include "ns3/uinteger.h"

#include <cmath>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("XPassQueueDisc");

NS_OBJECT_ENSURE_REGISTERED(XPassQueueDisc);

TypeId
XPassQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::XPassQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("Internet")
            .AddConstructor<XPassQueueDisc>()
            .AddAttribute("MaxSize",
                          "The maximum number of packets accepted by the DATA band.",
                          QueueSizeValue(QueueSize("100p")),
                          MakeQueueSizeAccessor(&QueueDisc::SetMaxSize, &QueueDisc::GetMaxSize),
                          MakeQueueSizeChecker())
            .AddAttribute("CreditQueueMaxSize",
                          "Capacity of the CREDIT band (reference default: 84*10 = 840 bytes).",
                          QueueSizeValue(QueueSize("840B")),
                          MakeQueueSizeAccessor(&XPassQueueDisc::m_creditQueueMaxSize),
                          MakeQueueSizeChecker())
            .AddAttribute("CreditTokenRate",
                          "Refill rate of the CREDIT band's token bucket, in credit wire "
                          "bytes/sec. Must be set to linkRate * creditSize / (creditSize + "
                          "dataWireSize) so the DATA triggered by the credits this port lets "
                          "through exactly fills the reverse-direction link; should normally "
                          "match XPassL4Protocol::MaxCreditRate. The default is the "
                          "reference's value for a 10Gbps link (64734895 B/s).",
                          DataRateValue(DataRate(uint64_t{64734895} * 8)),
                          MakeDataRateAccessor(&XPassQueueDisc::m_creditTokenRate),
                          MakeDataRateChecker())
            .AddAttribute("CreditBucketMaxTokens",
                          "Token bucket capacity in bytes for the CREDIT band (reference "
                          "default: 840, matching CreditQueueMaxSize).",
                          UintegerValue(840),
                          MakeUintegerAccessor(&XPassQueueDisc::m_maxCreditTokens),
                          MakeUintegerChecker<uint32_t>(1));
    return tid;
}

XPassQueueDisc::XPassQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::MULTIPLE_QUEUES),
      m_creditTokens(0)
{
    NS_LOG_FUNCTION(this);
}

XPassQueueDisc::~XPassQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

bool
XPassQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
    NS_LOG_FUNCTION(this << item);

    uint8_t tos = 0;
    auto ipv4Item = DynamicCast<Ipv4QueueDiscItem>(item);
    if (ipv4Item)
    {
        tos = ipv4Item->GetHeader().GetTos();
    }

    uint32_t band = (tos == XPASS_CREDIT_TOS) ? CREDIT_BAND : DATA_BAND;

    bool retval = GetInternalQueue(band)->Enqueue(item);
    // If Queue::Enqueue fails, QueueDisc::DropBeforeEnqueue is called by the
    // internal queue because QueueDisc::AddInternalQueue sets the trace
    // callback -- this is the actual congestion signal the credit-issuer
    // observes indirectly via the credit_seq gap on returning DATA packets.

    NS_LOG_LOGIC("Band " << band << " size: " << GetInternalQueue(band)->GetNPackets()
                         << " packets, " << GetInternalQueue(band)->GetNBytes() << " bytes");

    return retval;
}

Ptr<QueueDiscItem>
XPassQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);

    // Strict priority: DATA band always wins if non-empty.
    Ptr<QueueDiscItem> item = GetInternalQueue(DATA_BAND)->Dequeue();
    if (item)
    {
        return item;
    }

    Ptr<const QueueDiscItem> peeked = GetInternalQueue(CREDIT_BAND)->Peek();
    if (!peeked)
    {
        return nullptr;
    }

    // Charge the credit's nominal wire footprint: GetSize() is the IP packet
    // size, +2B point-to-point framing brings it to the same 84B the
    // endpoints' pacing loop accounts with (see XPassL4Protocol::EmitCredit).
    uint32_t pktSize = peeked->GetSize() + 2;
    Time now = Simulator::Now();
    double delta = (now - m_timeCheckPoint).GetSeconds();

    int64_t tokens =
        (int64_t)m_creditTokens + (int64_t)std::round(delta * (m_creditTokenRate.GetBitRate() / 8.0));
    if (tokens > (int64_t)m_maxCreditTokens)
    {
        tokens = m_maxCreditTokens;
    }
    tokens -= pktSize;

    if (tokens >= 0)
    {
        item = GetInternalQueue(CREDIT_BAND)->Dequeue();
        if (!item)
        {
            NS_LOG_DEBUG("Expected the peeked credit packet, got none.");
            return nullptr;
        }
        m_timeCheckPoint = now;
        m_creditTokens = (uint32_t)tokens;
        return item;
    }

    // Not enough tokens yet: schedule a wake-up once there will be.
    if (m_wakeEvent.IsExpired())
    {
        NS_ASSERT_MSG(m_creditTokenRate.GetBitRate() > 0, "CreditTokenRate must be positive");
        Time requiredDelay = m_creditTokenRate.CalculateBytesTxTime((uint32_t)(-tokens));
        m_wakeEvent = Simulator::Schedule(requiredDelay, &QueueDisc::Run, this);
    }
    return nullptr;
}

Ptr<const QueueDiscItem>
XPassQueueDisc::DoPeek()
{
    NS_LOG_FUNCTION(this);

    Ptr<const QueueDiscItem> item = GetInternalQueue(DATA_BAND)->Peek();
    if (item)
    {
        return item;
    }
    return GetInternalQueue(CREDIT_BAND)->Peek();
}

bool
XPassQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("XPassQueueDisc cannot have classes");
        return false;
    }

    if (GetNPacketFilters() != 0)
    {
        NS_LOG_ERROR("XPassQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        ObjectFactory factory;
        factory.SetTypeId("ns3::DropTailQueue<QueueDiscItem>");

        factory.Set("MaxSize", QueueSizeValue(GetMaxSize()));
        AddInternalQueue(factory.Create<InternalQueue>());

        factory.Set("MaxSize", QueueSizeValue(m_creditQueueMaxSize));
        AddInternalQueue(factory.Create<InternalQueue>());
    }

    if (GetNInternalQueues() != 2)
    {
        NS_LOG_ERROR("XPassQueueDisc needs exactly 2 internal queues (data, credit)");
        return false;
    }

    return true;
}

void
XPassQueueDisc::InitializeParams()
{
    NS_LOG_FUNCTION(this);
    m_creditTokens = m_maxCreditTokens;
    m_timeCheckPoint = Simulator::Now();
    m_wakeEvent = EventId();
}

} // namespace ns3
