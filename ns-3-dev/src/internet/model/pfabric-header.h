/*
 * Copyright (c) 2025 MIT 
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 */

#ifndef PFABRIC_HEADER_H
#define PFABRIC_HEADER_H


#include "ns3/buffer.h"
#include "ns3/header.h"


#include <stdint.h>
namespace ns3
{



class pFabricHeader : public Header
{
  public:
    pFabricHeader();
    pFabricHeader(const pFabricHeader& header);
    friend std::ostream& operator<<(std::ostream& os, const pFabricHeader& tc);


    void SetPriority(uint32_t priority);

    uint32_t GetPriority() const;

    /**
     * @brief Get the type ID.
     * @return the object TypeId
     */
    static TypeId GetTypeId();
    TypeId GetInstanceTypeId() const override;
    void Print(std::ostream& os) const override;
    uint32_t GetSerializedSize() const override;
    void Serialize(Buffer::Iterator start) const override;
    uint32_t Deserialize(Buffer::Iterator start) override;

  private:

    uint32_t m_priority{0};          	       //!< Priority for network resource
};

} // namespace ns3

#endif /* PFABRIC_HEADER */
