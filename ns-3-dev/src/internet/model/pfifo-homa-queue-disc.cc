/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#include "pfifo-homa-queue-disc.h"

#include "ipv4-queue-disc-item.h"

#include "ns3/log.h"
#include "ns3/object-factory.h"
#include "ns3/queue.h"
#include "ns3/uinteger.h"

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("PfifoHomaQueueDisc");

NS_OBJECT_ENSURE_REGISTERED(PfifoHomaQueueDisc);

TypeId
PfifoHomaQueueDisc::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::PfifoHomaQueueDisc")
            .SetParent<QueueDisc>()
            .SetGroupName("Internet")
            .AddConstructor<PfifoHomaQueueDisc>()
            .AddAttribute("MaxSize",
                          "The maximum number of packets accepted by this queue disc.",
                          QueueSizeValue(QueueSize("1000p")),
                          MakeQueueSizeAccessor(&QueueDisc::SetMaxSize, &QueueDisc::GetMaxSize),
                          MakeQueueSizeChecker())
            .AddAttribute("NumBands",
                          "The number of priority bands the queue disc has.",
                          UintegerValue(4),
                          MakeUintegerAccessor(&PfifoHomaQueueDisc::m_numBands),
                          MakeUintegerChecker<uint8_t>(1));
    return tid;
}

PfifoHomaQueueDisc::PfifoHomaQueueDisc()
    : QueueDisc(QueueDiscSizePolicy::MULTIPLE_QUEUES, QueueSizeUnit::PACKETS)
{
    NS_LOG_FUNCTION(this);
}

PfifoHomaQueueDisc::~PfifoHomaQueueDisc()
{
    NS_LOG_FUNCTION(this);
}

bool
PfifoHomaQueueDisc::DoEnqueue(Ptr<QueueDiscItem> item)
{
    NS_LOG_FUNCTION(this << item);

    if (GetCurrentSize() >= GetMaxSize())
    {
        NS_LOG_LOGIC("Queue disc limit exceeded -- dropping packet");
        DropBeforeEnqueue(item, LIMIT_EXCEEDED_DROP);
        return false;
    }

    // Homa carries the packet priority in the TOS byte of the IP header
    uint8_t priority = 0;
    auto ipv4Item = DynamicCast<Ipv4QueueDiscItem>(item);
    if (ipv4Item)
    {
        priority = ipv4Item->GetHeader().GetTos();
    }

    auto band = (uint32_t)priority;
    if (band >= m_numBands)
    {
        band = m_numBands - 1;
    }

    bool retval = GetInternalQueue(band)->Enqueue(item);

    // If Queue::Enqueue fails, QueueDisc::DropBeforeEnqueue is called by the
    // internal queue because QueueDisc::AddInternalQueue sets the trace callback

    if (!retval)
    {
        NS_LOG_WARN("Packet enqueue failed. Check the size of the internal queues");
    }

    NS_LOG_LOGIC("Number packets band " << band << ": " << GetInternalQueue(band)->GetNPackets());

    return retval;
}

Ptr<QueueDiscItem>
PfifoHomaQueueDisc::DoDequeue()
{
    NS_LOG_FUNCTION(this);

    Ptr<QueueDiscItem> item;

    for (uint32_t i = 0; i < GetNInternalQueues(); i++)
    {
        if ((item = GetInternalQueue(i)->Dequeue()))
        {
            NS_LOG_LOGIC("Popped from band " << i << ": " << item);
            NS_LOG_LOGIC("Number packets band " << i << ": "
                                                << GetInternalQueue(i)->GetNPackets());
            return item;
        }
    }

    NS_LOG_LOGIC("Queue empty");
    return item;
}

Ptr<const QueueDiscItem>
PfifoHomaQueueDisc::DoPeek()
{
    NS_LOG_FUNCTION(this);

    Ptr<const QueueDiscItem> item;

    for (uint32_t i = 0; i < GetNInternalQueues(); i++)
    {
        if ((item = GetInternalQueue(i)->Peek()))
        {
            NS_LOG_LOGIC("Peeked from band " << i << ": " << item);
            NS_LOG_LOGIC("Number packets band " << i << ": "
                                                << GetInternalQueue(i)->GetNPackets());
            return item;
        }
    }

    NS_LOG_LOGIC("Queue empty");
    return item;
}

bool
PfifoHomaQueueDisc::CheckConfig()
{
    NS_LOG_FUNCTION(this);
    if (GetNQueueDiscClasses() > 0)
    {
        NS_LOG_ERROR("PfifoHomaQueueDisc cannot have classes");
        return false;
    }

    if (GetNPacketFilters() != 0)
    {
        NS_LOG_ERROR("PfifoHomaQueueDisc needs no packet filter");
        return false;
    }

    if (GetNInternalQueues() == 0)
    {
        // Create m_numBands DropTail queues with GetLimit() packets each
        ObjectFactory factory;
        factory.SetTypeId("ns3::DropTailQueue<QueueDiscItem>");
        factory.Set("MaxSize", QueueSizeValue(GetMaxSize()));
        for (uint8_t i = 0; i < m_numBands; i++)
        {
            AddInternalQueue(factory.Create<InternalQueue>());
        }
    }

    if (GetNInternalQueues() != m_numBands)
    {
        NS_LOG_ERROR("PfifoHomaQueueDisc needs " << (uint16_t)m_numBands << " internal queues");
        return false;
    }

    for (uint8_t i = 0; i < m_numBands; i++)
    {
        if (GetInternalQueue(i)->GetMaxSize().GetUnit() != QueueSizeUnit::PACKETS)
        {
            NS_LOG_ERROR("PfifoHomaQueueDisc needs internal queues operating in packet mode");
            return false;
        }
    }

    for (uint8_t i = 0; i < m_numBands; i++)
    {
        if (GetInternalQueue(i)->GetMaxSize() < GetMaxSize())
        {
            NS_LOG_ERROR("The capacity of some internal queue(s) is less than the queue disc "
                         "capacity");
            return false;
        }
    }

    return true;
}

void
PfifoHomaQueueDisc::InitializeParams()
{
    NS_LOG_FUNCTION(this);
}

} // namespace ns3
