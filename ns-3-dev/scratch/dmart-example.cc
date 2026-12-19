/*
 * dmart-example.cc: the smallest useful DMart simulation.
 *
 * Two racks of four hosts, 50 Gbps host links, one 200 Gbps spine. Eleven
 * flows with four different objectives share the network for a few
 * milliseconds; every flow bids in the per-link auctions with the policy of
 * its objective. At the end the program prints each flow's completion time
 * and writes the observed clearing prices to results/AITraces/maxbid-0.dat.
 *
 *   ./ns3 run dmart-example                       # DMart (FIFO)
 *   ./ns3 run "dmart-example --prio=1"            # DMart (Prio)
 *   ./ns3 run "dmart-example --rto_backoff=0"     # fixed 200 us timeout
 *
 * To refit the bidding tables from the prices this run observed and run again:
 *   python3 scripts/dmart_loop.py --sim dmart-example --rounds 3
 *
 * Start from this file for your own topology and workload; docs/USING_DMART.md
 * explains the knobs.
 */
#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/dmart-helper.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"

#include <iomanip>
#include <set>

using namespace ns3;

// Called by every sender when its flow completes.
static void
FlowDone(uint16_t fid, double deadline, double fct, uint64_t bytes, double /*hops*/, uint16_t appid,
         double minbw, uint8_t objective, uint16_t /*sloid*/)
{
    static const char* names[] = {"MinBandwidth", "Latency", "Deadline", "Coflow", "BestEffort"};
    static std::set<uint16_t> seen; // the socket reports twice (data done, connection closed)
    if (!seen.insert(fid).second)
    {
        return;
    }
    std::cout << std::fixed << std::setprecision(1) << "flow " << std::setw(3) << fid << "  "
              << std::setw(12) << (objective < 5 ? names[objective] : "?") << "  " << std::setw(9)
              << bytes << " B  FCT " << std::setw(8) << fct << " us";
    if (objective == DMART_DEADLINE)
    {
        std::cout << "  deadline " << deadline << " us " << (fct <= deadline ? "met" : "MISSED");
    }
    if (objective == DMART_MIN_BANDWIDTH)
    {
        std::cout << "  share of link " << std::setprecision(2) << minbw;
    }
    if (objective == DMART_COFLOW)
    {
        std::cout << "  coflow " << appid;
    }
    std::cout << "\n";
}

int
main(int argc, char* argv[])
{
    uint32_t prio = 0;
    bool rtoBackoff = true;
    std::string results = "results";
    CommandLine cmd(__FILE__);
    cmd.AddValue("prio", "0 = DMart (FIFO), 1 = DMart (Prio)", prio);
    cmd.AddValue("rto_backoff", "1 = RFC 6298 timeout doubling, 0 = fixed 200 us timeout", rtoBackoff);
    cmd.AddValue("results", "directory for the price samples (AITraces/maxbid-0.dat)", results);
    cmd.Parse(argc, argv);

    // 1. Market stack defaults, before anything is created.
    DmartHelper dmart;
    dmart.SetQueueType(prio ? DmartHelper::PRIO : DmartHelper::FIFO);
    dmart.SetHostLinkRate(DataRate("50Gbps"));
    dmart.SetRtoBackoff(rtoBackoff);
    dmart.ConfigureDefaults();

    // 2. Topology: 2 leaves x 4 hosts, one spine.
    const uint32_t hostsPerLeaf = 4;
    NodeContainer leaves, spine, hosts;
    leaves.Create(2);
    spine.Create(1);
    hosts.Create(2 * hostsPerLeaf);
    InternetStackHelper internet;
    internet.Install(leaves);
    internet.Install(spine);
    internet.Install(hosts);

    PointToPointHelper hostLink, upLink;
    hostLink.SetDeviceAttribute("DataRate", StringValue("50Gbps"));
    hostLink.SetChannelAttribute("Delay", StringValue("1us"));
    upLink.SetDeviceAttribute("DataRate", StringValue("200Gbps"));
    upLink.SetChannelAttribute("Delay", StringValue("1us"));

    NetDeviceContainer hostDevs, upDevs;
    for (uint32_t h = 0; h < hosts.GetN(); ++h)
    {
        hostDevs.Add(hostLink.Install(leaves.Get(h / hostsPerLeaf), hosts.Get(h)));
    }
    for (uint32_t l = 0; l < leaves.GetN(); ++l)
    {
        upDevs.Add(upLink.Install(leaves.Get(l), spine.Get(0)));
    }

    // 3. Market queues on every port, price recorders on every host.
    dmart.InstallHosts(hosts);
    dmart.InstallQueues(hostDevs, 1);
    dmart.InstallQueues(upDevs, 4); // 200 Gbps uplink fed by 50 Gbps hosts: 4 winners per RTT

    Ipv4AddressHelper ip;
    ip.SetBase("10.0.0.0", "255.255.255.252");
    std::vector<Ipv4Address> hostAddr(hosts.GetN());
    for (uint32_t h = 0; h < hosts.GetN(); ++h)
    {
        NetDeviceContainer pair(hostDevs.Get(2 * h), hostDevs.Get(2 * h + 1));
        hostAddr[h] = ip.Assign(pair).GetAddress(1);
        ip.NewNetwork();
    }
    for (uint32_t l = 0; l < leaves.GetN(); ++l)
    {
        ip.Assign(NetDeviceContainer(upDevs.Get(2 * l), upDevs.Get(2 * l + 1)));
        ip.NewNetwork();
    }
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    // 4. Receivers.
    const uint16_t port = 5000;
    PacketSinkHelper sink("ns3::TcpSocketFactory", InetSocketAddress(Ipv4Address::GetAny(), port));
    ApplicationContainer sinks = sink.Install(hosts);
    sinks.Start(Seconds(0.0));

    // 5. Flows. Each is a BulkSendApplication whose "Objective" attribute
    //    picks the bidding policy. All start within 100 us of each other, so
    //    the links are contended and the auctions matter.
    struct Flow
    {
        uint32_t src, dst;
        uint64_t bytes;
        DmartObjective objective;
        double deadlineUs; // Deadline flows only
        uint16_t coflowId; // Coflow flows only
        double startUs;
    };
    std::vector<Flow> flows = {
        {0, 4, 20000, DMART_LATENCY, 0, 0, 0},         {1, 5, 50000, DMART_LATENCY, 0, 0, 10},
        {2, 6, 2000000, DMART_BEST_EFFORT, 0, 0, 0},   {3, 7, 3000000, DMART_BEST_EFFORT, 0, 0, 5},
        {4, 0, 500000, DMART_DEADLINE, 400, 0, 20},    {5, 1, 1000000, DMART_DEADLINE, 1500, 0, 20},
        {6, 2, 4000000, DMART_MIN_BANDWIDTH, 0, 0, 0}, {7, 3, 4000000, DMART_MIN_BANDWIDTH, 0, 0, 0},
        {0, 5, 300000, DMART_COFLOW, 0, 100, 50},      {1, 6, 600000, DMART_COFLOW, 0, 100, 50},
        {2, 7, 900000, DMART_COFLOW, 0, 100, 50},
    };
    uint16_t fid = 1;
    for (const Flow& f : flows)
    {
        BulkSendHelper src("ns3::TcpSocketFactory", InetSocketAddress(hostAddr[f.dst], port));
        src.SetAttribute("MaxBytes", UintegerValue(f.bytes));
        src.SetAttribute("SendSize", UintegerValue(1436));
        src.SetAttribute("Objective", EnumValue(f.objective));
        src.SetAttribute("FlowId", UintegerValue(fid));
        src.SetAttribute("AppId", UintegerValue(f.coflowId ? f.coflowId : fid));
        src.SetAttribute("Deadline", DoubleValue(f.deadlineUs));
        src.SetAttribute("NumHops", UintegerValue(f.src / hostsPerLeaf == f.dst / hostsPerLeaf ? 2 : 4));
        src.SetAttribute("SrcHost", UintegerValue(f.src));
        src.SetAttribute("DstHost", UintegerValue(f.dst));
        ApplicationContainer app = src.Install(hosts.Get(f.src));
        app.Start(MicroSeconds(1000 + static_cast<uint64_t>(f.startUs)));
        ++fid;
    }
    // Print each flow when it completes (the application's "FlowStats" trace).
    Config::ConnectWithoutContext("/NodeList/*/ApplicationList/*/$ns3::BulkSendApplication/FlowStats",
                                  MakeCallback(&FlowDone));

    std::cout << "DMart (" << (prio ? "Prio" : "FIFO") << "), " << flows.size() << " flows\n";
    Simulator::Stop(Seconds(0.5));
    Simulator::Run();
    dmart.WritePriceSamples(hosts, results);
    Simulator::Destroy();
    std::cout << "price samples: " << results << "/AITraces/maxbid-0.dat\n";
    return 0;
}
