/*
 * DmartHelper: install the DMart market stack in an ns-3 simulation.
 *
 * DMart runs a second-price auction for every link in every RTT. Three
 * pieces are needed on top of a plain ns-3 topology:
 *   1. the TcpMarket congestion control on every sender (bids, probes,
 *      reacts to auction outcomes),
 *   2. a market queue disc on every link (runs the auction; FIFO or PIFO
 *      variant = "DMart (FIFO)" / "DMart (Prio)" in the paper),
 *   3. a BidRegistrar on every host (records the clearing prices that the
 *      bidding-policy refit reads).
 *
 * Usage (see scratch/dmart-example.cc and docs/USING_DMART.md):
 *
 *   DmartHelper dmart;
 *   dmart.SetQueueType(DmartHelper::FIFO);          // or PRIO
 *   dmart.SetHostLinkRate(DataRate("50Gbps"));
 *   dmart.ConfigureDefaults();                      // before creating nodes/sockets
 *   ... build topology ...
 *   dmart.InstallHosts(hosts);
 *   dmart.InstallQueues(hostLinkDevices, 1);        // host <-> switch ports
 *   dmart.InstallQueues(uplinkDevices, overcommit); // switch <-> switch ports
 *   ... create flows: BulkSendApplication with the "Objective" attribute ...
 *   Simulator::Run();
 *   dmart.WritePriceSamples(hosts, "results");      // -> results/AITraces/maxbid-0.dat
 *
 * The flows then bid from the tables in src/internet/model/*_bid_strategy_*.csv;
 * scripts/dmart_loop.py refits those tables from the price samples.
 */
#ifndef DMART_HELPER_H
#define DMART_HELPER_H

#include "ns3/data-rate.h"
#include "ns3/net-device-container.h"
#include "ns3/node-container.h"
#include "ns3/queue-disc-container.h"

#include <string>

namespace ns3
{

class DmartHelper
{
  public:
    /** Which market queue disc the switches run. */
    enum QueueType
    {
        FIFO = 0, //!< DMart (FIFO): winners send, losers pause; packets served in order
        PRIO = 1  //!< DMart (Prio): everybody sends; a bid-ordered priority queue
    };

    DmartHelper();

    void SetQueueType(QueueType type);
    /** Rate of the host access links; the senders size their bursts and bids with it. */
    void SetHostLinkRate(DataRate rate);
    /** Queue limit of every market queue disc (ns-3 QueueSize syntax, default "100p"). */
    void SetQueueSize(const std::string& size);
    /** For non-DMart TCP variants in the same simulation: true (default) doubles the
     *  retransmit timeout after every consecutive timeout (RFC 6298); false keeps it at
     *  MinRto. DMart senders always keep the fixed MinRto. */
    void SetRtoBackoff(bool backoff);
    /** Minimum retransmit timeout (default 200 us). */
    void SetMinRto(Time rto);

    /** Set every ns-3 default the market needs (socket type, queue disc size,
     *  timeouts, link rate). Call it before any node or socket is created. */
    void ConfigureDefaults() const;
    /** Queue-disc TypeId name selected by SetQueueType. */
    std::string GetQueueDiscTypeId() const;
    /** Install the market queue disc on these devices. overcommit = how many
     *  concurrent winners a port admits per RTT (the paper uses the ratio of
     *  the port's rate to the host link rate: 1 on host links, 4 on 200 Gbps
     *  uplinks fed by 50 Gbps hosts). */
    QueueDiscContainer InstallQueues(const NetDeviceContainer& devices, uint32_t overcommit = 1);
    /** Give every host a BidRegistrar (price recorder). */
    void InstallHosts(const NodeContainer& hosts) const;
    /** After Simulator::Run(): write the clearing prices every host observed to
     *  <dir>/AITraces/maxbid-0.dat, the input of scripts/plot_bid.py. */
    void WritePriceSamples(const NodeContainer& hosts, const std::string& dir) const;

  private:
    QueueType m_queueType;
    DataRate m_hostLinkRate;
    std::string m_queueSize;
    bool m_rtoBackoff;
    Time m_minRto;
    uint32_t m_nextQueueId;
};

} // namespace ns3

#endif /* DMART_HELPER_H */
