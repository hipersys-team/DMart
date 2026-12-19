/* -*- Mode:C++; c-file-style:"gnu"; indent-tabs-mode:nil; -*- */
/*
 * Copyright (c) 2017 Universita' degli Studi di Napoli Federico II
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation;
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 * Authors:  Stefano Avallone <stavallo@unina.it>
 */

#ifndef PFABRIC_QUEUE_DISC_H
#define PFABRIC_QUEUE_DISC_H

#include "ns3/queue-disc.h"

namespace ns3 {

class pFabricQueueItem {

public:
    Ptr<QueueDiscItem> m_item;
    uint32_t m_priority;
    uint16_t m_flowId;

    pFabricQueueItem (Ptr<QueueDiscItem> item, uint16_t flowid, uint32_t priority);    
    ~pFabricQueueItem();

};




class pFabricInternalQueue : public Object {

public: 
    TracedValue<uint32_t> m_nPackets;
    TracedValue<uint32_t> m_nBytes;

    static TypeId GetTypeId ();
    
    pFabricInternalQueue();
    ~pFabricInternalQueue();
    
    bool SetMaxSize(QueueSize size);
    
    Ptr<QueueDiscItem> DoEnqueue(Ptr<QueueDiscItem> item);
    Ptr<QueueDiscItem> DoDequeue ();
    QueueSize GetMaxSize () const;
    QueueSize GetCurrentSize () const;
    void Print();

private:
    std::vector<pFabricQueueItem> m_queue;
    QueueSize m_maxSize;

};




class pFabricQueueDisc : public QueueDisc {
public:

    static TypeId GetTypeId ();
    pFabricQueueDisc ();
    
    ~pFabricQueueDisc();
    
    
    // Reasons for dropping packets
    static constexpr const char* LIMIT_EXCEEDED_DROP =
        "Queue disc limit exceeded"; //!< Packet dropped due to queue disc limit exceededpublic:

private:
    bool SetMaxSize (QueueSize size);
    QueueSize GetMaxSize (void) const;
    bool DoEnqueue (Ptr<QueueDiscItem> item);
    Ptr<QueueDiscItem> DoDequeue (void);
    Ptr<const QueueDiscItem> DoPeek (void);
    bool CheckConfig (void);
    void InitializeParams (void);
    
    Ptr<pFabricInternalQueue> m_internalQueue;

};

} // namespace ns3

#endif /* PFABRIC_QUEUE_DISC_H */
