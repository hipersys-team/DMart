/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Reproduction of two experiments from the NDP paper [1], comparing this
 * tree's NDP port against DCTCP under the paper's own settings:
 *
 * Figure 15: "FCT for 90KB flows with random background load, 432 node
 *   FatTree". Three-tier fat-tree (k=12: 432 hosts), 10Gbps links. Two
 *   probe hosts (in different pods, otherwise idle) repeatedly exchange
 *   90KB transfers ping-pong style; every OTHER host sources four
 *   long-running flows to random destinations (excluding the probe pair,
 *   so the probes see standing network queues but no endpoint contention).
 *   Output: CDF of the probe flows' FCTs. Paper result: NDP's worst case
 *   is ~2x the theoretical optimum; median ~3x lower than DCTCP, ~4x
 *   lower at the 99th percentile.
 *
 * Figure 23: "FCTs for the Facebook web workload in the oversubscribed
 *   topology". Three-tier fat-tree, 512 servers, 10Gbps to the ToR,
 *   ToR->aggregation capacity 4x less than server-facing (4:1
 *   oversubscription). Flow sizes drawn from the Facebook web-server
 *   distribution ([34] Fig 6a; CDF/fb_web_cdf.txt); closed-loop arrivals
 *   with a median inter-flow gap of 1ms; load set by the number of
 *   simultaneous connections per host (paper: 5 = moderate, 10 = high).
 *   Output: CDF of all FCTs. Paper result: NDP median ~half of DCTCP's at
 *   moderate load and a third at the 99th percentile; still slightly
 *   better in median and tail at high load.
 *
 * Paper-exact protocol settings used here:
 *   NDP:   8-packet switch data queues, 10:1 control/data WRR,
 *          IW = 30 packets, per-packet multipath (spraying) on by default
 *          (--spray=0 for per-flow ECMP instead).
 *   DCTCP: 200-packet switch queues, ECN marking threshold 30 packets,
 *          per-flow ECMP (as in the paper).
 *
 * Known deviations from the paper (kept deliberately):
 *   - 1500B wire packets (this tree's segmentSize=1436 convention); the
 *     paper's simulations mostly use a 9KB MTU. Paper Fig 17 shows the
 *     1.5K-MTU permutation utilization within a few percent of 9K.
 *   - DCTCP flows here are one connection per transfer with the FCT clock
 *     started at handshake completion (this tree's convention), standing
 *     in for the paper's persistent connections.
 *
 * [1] M. Handley et al., "Re-architecting Datacenter Networks and Stacks
 *     for Low Latency and High Performance", SIGCOMM '17.
 * [34] A. Roy et al., "Inside the social network's (datacenter) network",
 *     SIGCOMM '15.
 */

#include "ns3/applications-module.h"
#include "ns3/coflow-bid-predictor.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/ndp-l4-protocol.h"
#include "ns3/ndp-packet-sink.h"
#include "ns3/ndp-queue-disc.h"
#include "ns3/ndp-send-application.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/rng-seed-manager.h"
#include "ns3/traffic-control-module.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("NdpPaperFig15And23");

/*----------------------------------------------------------------------------
 * Globals
 *--------------------------------------------------------------------------*/

static bool g_isNdp = false;
static uint32_t g_figure = 15;
static double g_stopTime = 1.15;   // simulation end (traffic starts at t=1)
static double g_trafficStart = 1.0;
static uint32_t g_segmentSize = 1436;
static std::string g_linkRateStr = "10Gbps";
static double g_linkRateBps = 10e9;

// Topology handles (filled by the builders)
static std::vector<Ptr<Node>> g_hosts;        // flat host list
static std::vector<Ipv4Address> g_hostAddr;   // host i's address on its access link
static std::vector<uint32_t> g_hostPod;       // host i -> pod index
static std::vector<uint32_t> g_hostEdge;      // host i -> global edge/ToR index
static NetDeviceContainer g_coreDevices;      // core-switch-side devices (fig 23 utilization)

// Flow bookkeeping
static uint16_t g_nextFlowId = 1;
static std::vector<uint16_t> g_nextPortOnHost; // per-destination-host next sink port

// Probe (fig 15) state
static uint32_t g_probeA = 0;
static uint32_t g_probeB = 0;
static const uint64_t kProbeBytes = 90000;
static std::vector<double> g_probeFcts; // us

// The TCP FlowStats trace can fire more than once per flow (retransmitted
// final ACKs re-enter the completion path); the market-simulator dedupes by
// flowid and so must we, or every duplicate would spawn an extra probe/
// generator flow. Track the flowid each closed-loop slot is waiting on.
static uint16_t g_probeWaitFid = 0;
static std::vector<uint16_t> g_genWaitFid;
static std::vector<uint16_t> g_bgWaitFid;

// Fig-23 closed-loop generator state
struct FlowGen
{
    uint32_t host;
    Ptr<UniformRandomVariable> dstRv;
    Ptr<ExponentialRandomVariable> gapRv;
};

static std::vector<FlowGen> g_gens;
static Ptr<EmpiricalRandomVariable> g_fbWebRv;
static std::vector<double> g_allFcts;      // us, fig 23
static std::vector<uint64_t> g_allSizes;   // bytes, fig 23
static uint64_t g_coreBytes = 0;           // bytes leaving core switches

// Shared dummy market-machinery objects the BulkSendApplication path expects
static Ptr<CoflowBidPredictor> g_cflowTool;
static std::vector<uint32_t> g_dummyValue;
static std::vector<double> g_dummyMetric;

/*----------------------------------------------------------------------------
 * Helpers
 *--------------------------------------------------------------------------*/

static double
LoadCdfFromFile(std::string filename, Ptr<EmpiricalRandomVariable> rv)
{
    std::ifstream file(filename.c_str());
    if (!file.is_open())
    {
        NS_FATAL_ERROR("Could not open CDF file: " << filename);
    }
    std::string line;
    double mean = 0;
    double prevV = 0;
    double prevC = 0;
    bool first = true;
    while (std::getline(file, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::stringstream ss(line);
        std::string tok;
        std::getline(ss, tok, ',');
        double v = std::stod(tok);
        std::getline(ss, tok, ',');
        double c = std::stod(tok);
        rv->CDF(v, c);
        if (!first)
        {
            mean += 0.5 * (v + prevV) * (c - prevC);
        }
        first = false;
        prevV = v;
        prevC = c;
    }
    return mean;
}

static uint32_t
HopsBetween(uint32_t a, uint32_t b)
{
    if (g_hostEdge[a] == g_hostEdge[b])
    {
        return 2; // host -> ToR -> host
    }
    if (g_hostPod[a] == g_hostPod[b])
    {
        return 4; // host -> ToR -> agg -> ToR -> host
    }
    return 6; // via core
}

static uint16_t
NextPortFor(uint32_t dstHost)
{
    uint16_t p = g_nextPortOnHost[dstHost];
    g_nextPortOnHost[dstHost] = (p >= 65500) ? 10000 : p + 1;
    return p;
}

/*----------------------------------------------------------------------------
 * Flow launchers. kind: 0 = fig15 probe, 1 = fig15 background,
 * 2 = fig23 closed-loop (genId identifies the generator).
 *--------------------------------------------------------------------------*/

static void StartFlow(uint32_t src, uint32_t dst, uint64_t bytes, uint32_t kind, uint32_t genId);

static void
FlowDone(uint32_t kind, uint32_t genId, uint16_t flowid, double deadline, double fct,
         uint64_t flowsize, double rtt, uint16_t appId, double minBw, uint8_t type, uint16_t sloid)
{
    if (Simulator::Now().GetSeconds() >= g_stopTime)
    {
        return;
    }

    if (kind == 0)
    {
        if (flowid != g_probeWaitFid)
        {
            return; // duplicate fire of an already-counted probe
        }
        g_probeWaitFid = 0; // consume immediately: duplicates in flight must miss
        g_probeFcts.push_back(fct);
        // Ping-pong: the reply transfer goes back the other way.
        std::swap(g_probeA, g_probeB);
        StartFlow(g_probeA, g_probeB, kProbeBytes, 0, 0);
    }
    else
    {
        if (flowid != g_genWaitFid[genId])
        {
            return; // duplicate fire of an already-counted flow
        }
        // Consume immediately: the next flow only starts after the gap, and
        // duplicate trace fires inside that window must not multiply the
        // generator.
        g_genWaitFid[genId] = 0;
        g_allFcts.push_back(fct);
        g_allSizes.push_back(flowsize);
        FlowGen& gen = g_gens[genId];
        double gap = gen.gapRv->GetValue();
        uint32_t dstH = gen.dstRv->GetInteger();
        if (dstH >= gen.host)
        {
            dstH++; // skip self while keeping the draw uniform
        }
        uint64_t sz = std::max<uint64_t>(1, static_cast<uint64_t>(g_fbWebRv->GetValue()));
        Simulator::Schedule(Seconds(gap), &StartFlow, gen.host, dstH, sz, 2, genId);
    }
}

// Background flows are restarted with their original endpoints, which the
// 9-argument trace signature has no room to carry; a small side table does.
static std::vector<std::pair<uint32_t, uint32_t>> g_bgPairs;

static void
BgFlowDone(uint32_t bgId, uint16_t flowid, double, double, uint64_t, double, uint16_t, double,
           uint8_t, uint16_t)
{
    if (Simulator::Now().GetSeconds() >= g_stopTime)
    {
        return;
    }
    if (flowid != g_bgWaitFid[bgId])
    {
        return; // duplicate fire of an already-restarted background flow
    }
    g_bgWaitFid[bgId] = 0; // consume immediately
    StartFlow(g_bgPairs[bgId].first, g_bgPairs[bgId].second, 3000000000ULL, 1, bgId);
}

static void
ConnectTcpFlowStats(Ptr<BulkSendApplication> app, uint32_t kind, uint32_t genId)
{
    Ptr<Socket> sock = app->GetSocket();
    if (!sock)
    {
        return;
    }
    if (kind == 1)
    {
        sock->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&BgFlowDone, genId));
    }
    else
    {
        sock->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowDone, kind, genId));
    }
}

static void
StartFlow(uint32_t src, uint32_t dst, uint64_t bytes, uint32_t kind, uint32_t genId)
{
    uint16_t fid = g_nextFlowId++;
    if (g_nextFlowId >= 65000)
    {
        g_nextFlowId = 1;
    }
    if (kind == 0)
    {
        g_probeWaitFid = fid;
    }
    else if (kind == 1)
    {
        g_bgWaitFid[genId] = fid;
    }
    else
    {
        g_genWaitFid[genId] = fid;
    }
    uint16_t port = NextPortFor(dst);
    uint32_t hops = HopsBetween(src, dst);
    Time now = Simulator::Now();
    double startSec = std::max(now.GetSeconds(), g_trafficStart);
    // This tree's Application::DoInitialize treats m_startTime as a delay
    // RELATIVE to when the app is added (see application.cc), not absolute.
    Time startDelay = Seconds(startSec) - now;

    if (g_isNdp)
    {
        Ptr<NdpPacketSink> sink = CreateObject<NdpPacketSink>();
        sink->SetAttribute("Local",
                           AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
        sink->m_flowid = fid;
        sink->m_appid = static_cast<uint16_t>(genId & 0xffff);
        sink->m_functype = 1;
        sink->m_deadline = 0;
        sink->m_numhops = hops;
        sink->m_flowStart = startSec;
        if (kind == 1)
        {
            sink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&BgFlowDone, genId));
        }
        else
        {
            sink->TraceConnectWithoutContext("FlowStats",
                                             MakeBoundCallback(&FlowDone, kind, genId));
        }
        sink->SetStartTime(startDelay);
        g_hosts[dst]->AddApplication(sink);

        Ptr<NdpSendApplication> app = CreateObject<NdpSendApplication>();
        app->SetAttribute("Remote", AddressValue(InetSocketAddress(g_hostAddr[dst], port)));
        app->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, bytes)));
        app->m_flowid = fid;
        app->m_appid = static_cast<uint16_t>(genId & 0xffff);
        app->m_functype = 1;
        app->m_deadline = 0;
        app->m_numhops = hops;
        app->SetStartTime(startDelay + NanoSeconds(1));
        g_hosts[src]->AddApplication(app);
    }
    else
    {
        Ptr<PacketSink> sink = CreateObject<PacketSink>();
        sink->SetAttribute("Protocol", TypeIdValue(TcpSocketFactory::GetTypeId()));
        sink->SetAttribute("Local",
                           AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
        sink->SetStartTime(startDelay);
        g_hosts[dst]->AddApplication(sink);

        Ptr<BulkSendApplication> app = CreateObject<BulkSendApplication>();
        app->SetAttribute("Protocol", TypeIdValue(TcpSocketFactory::GetTypeId()));
        app->SetAttribute("Remote", AddressValue(InetSocketAddress(g_hostAddr[dst], port)));
        app->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, bytes)));
        app->SetAttribute("SendSize", UintegerValue(g_segmentSize));
        app->m_flowid = fid;
        app->m_appid = static_cast<uint16_t>(genId & 0xffff);
        app->m_numhops = hops;
        app->m_flowtype = 1;
        app->m_functype = 1;
        app->m_deadline = 0;
        app->m_xsrc = src;
        app->m_xdst = dst;
        app->m_valuation = g_dummyValue;
        app->m_metric = g_dummyMetric;
        app->m_coflow_bidder = g_cflowTool;
        app->m_allow_register = 0;
        app->SetStartTime(startDelay + NanoSeconds(1));
        g_hosts[src]->AddApplication(app);

        Simulator::Schedule(startDelay + NanoSeconds(100), &ConnectTcpFlowStats, app, kind,
                            genId);
    }
}

/*----------------------------------------------------------------------------
 * Core-link utilization (fig 23): count every byte a core switch transmits.
 *--------------------------------------------------------------------------*/

static void
CoreTxTrace(Ptr<const Packet> p)
{
    g_coreBytes += p->GetSize();
}

/*----------------------------------------------------------------------------
 * Result summarization
 *--------------------------------------------------------------------------*/

static void
PrintPercentiles(const std::string& label, std::vector<double> v)
{
    if (v.empty())
    {
        std::cout << label << " : no samples\n";
        return;
    }
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) { return v[std::min(v.size() - 1, (size_t)(p * v.size()))]; };
    double mean = 0;
    for (double x : v)
    {
        mean += x;
    }
    mean /= v.size();
    std::cout << label << " : n=" << v.size() << " mean=" << mean << "us median=" << pct(0.50)
              << "us p90=" << pct(0.90) << "us p99=" << pct(0.99) << "us max=" << v.back()
              << "us\n";
}

/*----------------------------------------------------------------------------
 * main
 *--------------------------------------------------------------------------*/

int
main(int argc, char* argv[])
{
    uint32_t testType = 9; // 9 = NDP (matches market-simulator numbering), 4 = DCTCP
    uint32_t seed = 4;
    uint32_t k = 12;       // fig 15 fat-tree arity (12 -> 432 hosts, paper-exact)
    uint32_t conns = 5;    // fig 23 simultaneous connections per host (5 or 10 in the paper)
    uint32_t spray = 1;    // NDP per-packet multipath (paper-exact); 0 = per-flow ECMP
    double stop = 0;       // 0 = per-figure default

    CommandLine cmd;
    cmd.AddValue("figure", "Which paper figure to reproduce: 15 or 23", g_figure);
    cmd.AddValue("test_type", "9 = NDP, 4 = DCTCP", testType);
    cmd.AddValue("seed", "RNG seed", seed);
    cmd.AddValue("k", "Fig 15 fat-tree arity (even; 12 = paper's 432 hosts)", k);
    cmd.AddValue("conns", "Fig 23 connections per host (paper: 5 moderate, 10 high)", conns);
    cmd.AddValue("spray", "NDP per-packet multipath: 1 = on (paper), 0 = per-flow ECMP", spray);
    cmd.AddValue("stop", "Absolute sim stop time in seconds (traffic starts at t=1)", stop);
    cmd.Parse(argc, argv);

    NS_ABORT_MSG_IF(g_figure != 15 && g_figure != 23, "figure must be 15 or 23");
    NS_ABORT_MSG_IF(testType != 9 && testType != 4, "test_type must be 9 (NDP) or 4 (DCTCP)");
    NS_ABORT_MSG_IF(k < 4 || (k % 2) != 0, "k must be an even number >= 4");
    g_isNdp = (testType == 9);
    g_stopTime = (stop > 0) ? stop : (g_figure == 15 ? 1.15 : 1.2);

    RngSeedManager::SetSeed(seed);

    /*----- protocol configuration (paper settings) -----*/
    std::string qdiscTypeId;
    if (g_isNdp)
    {
        qdiscTypeId = "ns3::NdpQueueDisc";
        // "NDP switches use 8-packet output queues" (Sec 6.1); 10:1
        // control/data weighted round-robin (Sec 3.1).
        Config::SetDefault("ns3::NdpQueueDisc::DataMaxPackets", UintegerValue(8));
        Config::SetDefault("ns3::NdpQueueDisc::ControlMaxPackets", UintegerValue(1000));
        Config::SetDefault("ns3::NdpQueueDisc::WrrRatio", UintegerValue(10));
        Config::SetDefault("ns3::NdpL4Protocol::ReceiverLinkRate",
                           DataRateValue(DataRate(g_linkRateStr)));
        // "We used an IW of 30, in simulation and in deployment" (Sec 6.2).
        Config::SetDefault("ns3::NdpL4Protocol::InitialWindowBytes",
                           UintegerValue(30 * g_segmentSize));
        // "the maximum RTO could safely be as low as 1ms" (Sec 3.2.4).
        Config::SetDefault("ns3::NdpL4Protocol::RetransmitTimeout", TimeValue(MilliSeconds(1)));
        // Figs 15/23 use the paper's default fair (round-robin) pull queue;
        // priority is only enabled for the dedicated prioritization demos.
        Config::SetDefault("ns3::NdpL4Protocol::PrioritizePullQueue", BooleanValue(false));
        if (spray)
        {
            // "per-packet multipath forwarding" is core to the paper's design.
            Config::SetDefault("ns3::Ipv4GlobalRouting::RandomEcmpRouting", BooleanValue(true));
        }
    }
    else
    {
        qdiscTypeId = "ns3::RedQueueDisc";
        // "DCTCP ... use[s] 200 packet output queues ... marking thresholds
        // are 30 and 20 packets" (Sec 6.1; 30 is DCTCP's).
        Config::SetDefault("ns3::RedQueueDisc::MaxSize", QueueSizeValue(QueueSize("200p")));
        Config::SetDefault("ns3::RedQueueDisc::MinTh", DoubleValue(30));
        Config::SetDefault("ns3::RedQueueDisc::MaxTh", DoubleValue(30));
        Config::SetDefault("ns3::RedQueueDisc::UseEcn", BooleanValue(true));
        Config::SetDefault("ns3::RedQueueDisc::UseHardDrop", BooleanValue(false));
        Config::SetDefault("ns3::RedQueueDisc::MeanPktSize", UintegerValue(g_segmentSize));
        Config::SetDefault("ns3::RedQueueDisc::QW", DoubleValue(1));
        Config::SetDefault("ns3::TcpL4Protocol::SocketType",
                           TypeIdValue(TypeId::LookupByName("ns3::TcpDctcp")));
        Config::SetDefault("ns3::TcpDctcp::D2tcp", BooleanValue(false));
        Config::SetDefault("ns3::TcpSocketBase::UseEcn", EnumValue(TcpSocketState::On));
        Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(g_segmentSize));
        Config::SetDefault("ns3::TcpSocket::SndBufSize", UintegerValue(1 << 24));
        Config::SetDefault("ns3::TcpSocket::RcvBufSize", UintegerValue(1 << 24));
        // Same TCP plumbing the market-simulator uses (without these, stock
        // ns-3 TCP hits the OPEN->DISORDER dup-ACK assertion under load).
        Config::SetDefault("ns3::TcpSocket::InitialCwnd", UintegerValue(20));
        Config::SetDefault("ns3::TcpSocket::DelAckCount", UintegerValue(1));
        Config::SetDefault("ns3::TcpSocketBase::Sack", BooleanValue(true));
        Config::SetDefault("ns3::TcpSocketBase::MinRto", TimeValue(MicroSeconds(200)));
        Config::SetDefault("ns3::TcpSocket::DataRetries", UintegerValue(100000000));
        Config::SetDefault("ns3::TcpSocket::ConnCount", UintegerValue(100000000));
        Config::SetDefault("ns3::TcpSocketState::LinkRate",
                           DoubleValue(g_linkRateBps / 1e6)); // Mbps, market-sim convention
        Config::SetDefault("ns3::TcpL4Protocol::RecoveryType",
                           TypeIdValue(TypeId::LookupByName("ns3::TcpClassicRecovery")));
    }

    /*----- topology -----*/
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue(g_linkRateStr));
    p2p.SetChannelAttribute("Delay", TimeValue(MicroSeconds(1)));

    std::vector<NetDeviceContainer> allLinks;
    NodeContainer switches;

    if (g_figure == 15)
    {
        // Standard three-tier fat-tree, arity k: k pods x (k/2 edge + k/2
        // agg), (k/2)^2 cores, k/2 hosts per edge switch.
        uint32_t half = k / 2;
        uint32_t numCore = half * half;
        NodeContainer cores;
        cores.Create(numCore);
        switches.Add(cores);
        std::vector<NodeContainer> aggs(k);
        std::vector<NodeContainer> edges(k);
        for (uint32_t p = 0; p < k; ++p)
        {
            aggs[p].Create(half);
            edges[p].Create(half);
            switches.Add(aggs[p]);
            switches.Add(edges[p]);
        }
        for (uint32_t p = 0; p < k; ++p)
        {
            for (uint32_t e = 0; e < half; ++e)
            {
                for (uint32_t h = 0; h < half; ++h)
                {
                    Ptr<Node> host = CreateObject<Node>();
                    g_hosts.push_back(host);
                    g_hostPod.push_back(p);
                    g_hostEdge.push_back(p * half + e);
                    allLinks.push_back(p2p.Install(edges[p].Get(e), host));
                }
                for (uint32_t a = 0; a < half; ++a)
                {
                    allLinks.push_back(p2p.Install(edges[p].Get(e), aggs[p].Get(a)));
                }
            }
            for (uint32_t a = 0; a < half; ++a)
            {
                for (uint32_t c = 0; c < half; ++c)
                {
                    allLinks.push_back(p2p.Install(aggs[p].Get(a), cores.Get(a * half + c)));
                }
            }
        }
    }
    else
    {
        // Fig 23: 512 servers, three-tier, 4:1 oversubscribed at the ToR.
        // 8 pods x 4 ToRs x 16 hosts; each ToR has 16x10G down, 4x10G up
        // (one to each of the pod's 4 aggs); aggs are 1:1 (4 down, 4 up);
        // 16 cores, agg a in every pod connects to cores 4a..4a+3.
        const uint32_t numPods = 8;
        const uint32_t torsPerPod = 4;
        const uint32_t hostsPerTor = 16;
        const uint32_t aggsPerPod = 4;
        const uint32_t numCore = 16;
        NodeContainer cores;
        cores.Create(numCore);
        switches.Add(cores);
        for (uint32_t p = 0; p < numPods; ++p)
        {
            NodeContainer aggs;
            aggs.Create(aggsPerPod);
            switches.Add(aggs);
            for (uint32_t t = 0; t < torsPerPod; ++t)
            {
                Ptr<Node> tor = CreateObject<Node>();
                switches.Add(tor);
                for (uint32_t h = 0; h < hostsPerTor; ++h)
                {
                    Ptr<Node> host = CreateObject<Node>();
                    g_hosts.push_back(host);
                    g_hostPod.push_back(p);
                    g_hostEdge.push_back(p * torsPerPod + t);
                    allLinks.push_back(p2p.Install(tor, host));
                }
                for (uint32_t a = 0; a < aggsPerPod; ++a)
                {
                    allLinks.push_back(p2p.Install(tor, aggs.Get(a)));
                }
            }
            for (uint32_t a = 0; a < aggsPerPod; ++a)
            {
                for (uint32_t c = 0; c < 4; ++c)
                {
                    NetDeviceContainer dev = p2p.Install(aggs.Get(a), cores.Get(4 * a + c));
                    allLinks.push_back(dev);
                    g_coreDevices.Add(dev.Get(1)); // the core-switch-side device
                }
            }
        }
    }

    std::cout << "Topology: figure " << g_figure << ", " << g_hosts.size() << " hosts, "
              << switches.GetN() << " switches, " << allLinks.size() << " links, "
              << (g_isNdp ? "NDP" : "DCTCP") << (g_isNdp && spray ? " (packet spraying)" : "")
              << "\n";

    InternetStackHelper internet;
    internet.Install(switches);
    for (auto& h : g_hosts)
    {
        internet.Install(h);
    }

    NetDeviceContainer allDevsFlat;
    for (const auto& dc : allLinks)
    {
        for (uint32_t i = 0; i < dc.GetN(); ++i)
        {
            allDevsFlat.Add(dc.Get(i));
        }
    }

    TrafficControlHelper tch;
    tch.SetRootQueueDisc(qdiscTypeId);
    tch.Install(allDevsFlat);

    Ipv4AddressHelper ipv4;
    uint32_t subnet = 0;
    for (const auto& dc : allLinks)
    {
        std::ostringstream sb;
        sb << "10." << ((subnet >> 8) & 0xff) << "." << (subnet & 0xff) << ".0";
        ipv4.SetBase(Ipv4Address(sb.str().c_str()), "255.255.255.0");
        Ipv4InterfaceContainer ifc = ipv4.Assign(dc);
        ++subnet;
    }

    // Record each host's address (its access link's host-side interface).
    g_hostAddr.resize(g_hosts.size());
    for (uint32_t i = 0; i < g_hosts.size(); ++i)
    {
        Ptr<Ipv4> ip = g_hosts[i]->GetObject<Ipv4>();
        g_hostAddr[i] = ip->GetAddress(1, 0).GetLocal();
    }

    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    if (g_isNdp)
    {
        for (auto& h : g_hosts)
        {
            Ptr<NdpL4Protocol> ndp = CreateObject<NdpL4Protocol>();
            h->AggregateObject(ndp);
        }
    }

    g_nextPortOnHost.assign(g_hosts.size(), 10000);
    g_cflowTool = CreateObject<CoflowBidPredictor>();
    for (uint32_t i = 0; i < 100; ++i)
    {
        g_dummyMetric.push_back(i + 1.0);
        g_dummyValue.push_back(100 - i);
    }

    if (g_figure == 23)
    {
        for (uint32_t i = 0; i < g_coreDevices.GetN(); ++i)
        {
            g_coreDevices.Get(i)->TraceConnectWithoutContext("MacTx",
                                                             MakeCallback(&CoreTxTrace));
        }
    }

    /*----- traffic -----*/
    Ptr<UniformRandomVariable> jitterRv = CreateObject<UniformRandomVariable>();
    jitterRv->SetStream(1000);

    if (g_figure == 15)
    {
        // Probe pair: first host of pod 0, first host of the last pod.
        g_probeA = 0;
        g_probeB = g_hosts.size() - (k / 2) * (k / 2); // first host of last pod
        std::cout << "Probe hosts: " << g_probeA << " <-> " << g_probeB << "\n";

        // Background: every other host sources four long-running flows to
        // random destinations that exclude itself and the probe pair.
        Ptr<UniformRandomVariable> dstRv = CreateObject<UniformRandomVariable>();
        dstRv->SetStream(1001);
        dstRv->SetAttribute("Min", DoubleValue(0));
        dstRv->SetAttribute("Max", DoubleValue(g_hosts.size() - 1));
        uint32_t bgId = 0;
        for (uint32_t h = 0; h < g_hosts.size(); ++h)
        {
            if (h == g_probeA || h == g_probeB)
            {
                continue;
            }
            for (uint32_t f = 0; f < 4; ++f)
            {
                uint32_t dst;
                do
                {
                    dst = dstRv->GetInteger();
                } while (dst == h || dst == g_probeA || dst == g_probeB);
                g_bgPairs.emplace_back(h, dst);
                g_bgWaitFid.push_back(0);
                // Stagger starts across the first 10ms to avoid phase sync.
                double jit = jitterRv->GetValue(0.0, 0.01);
                Simulator::Schedule(Seconds(g_trafficStart + jit) - Seconds(0), &StartFlow, h,
                                    dst, 3000000000ULL, 1, bgId);
                bgId++;
            }
        }
        // Probe starts after the background has ramped for 50ms.
        Simulator::Schedule(Seconds(g_trafficStart + 0.05), &StartFlow, g_probeA, g_probeB,
                            kProbeBytes, 0, 0);
    }
    else
    {
        g_fbWebRv = CreateObject<EmpiricalRandomVariable>();
        g_fbWebRv->SetAttribute("Interpolate", BooleanValue(true));
        g_fbWebRv->SetStream(1100);
        double meanSize = LoadCdfFromFile("CDF/fb_web_cdf.txt", g_fbWebRv);
        std::cout << "Facebook web workload, mean flow size ~" << meanSize << " bytes, "
                  << conns << " connections per host\n";

        uint32_t nGens = g_hosts.size() * conns;
        g_gens.resize(nGens);
        g_genWaitFid.assign(nGens, 0);
        for (uint32_t h = 0; h < g_hosts.size(); ++h)
        {
            for (uint32_t c = 0; c < conns; ++c)
            {
                uint32_t id = h * conns + c;
                FlowGen& gen = g_gens[id];
                gen.host = h;
                gen.dstRv = CreateObject<UniformRandomVariable>();
                gen.dstRv->SetStream(2000 + id);
                gen.dstRv->SetAttribute("Min", DoubleValue(0));
                // Draw from [0, N-2]; StartFlow shifts >= self up by one.
                gen.dstRv->SetAttribute("Max", DoubleValue(g_hosts.size() - 2));
                gen.gapRv = CreateObject<ExponentialRandomVariable>();
                gen.gapRv->SetStream(200000 + id);
                // Median inter-flow gap of 1ms (Sec 6.4): exponential with
                // median 1ms has mean 1ms/ln(2).
                gen.gapRv->SetAttribute("Mean", DoubleValue(0.001 / std::log(2.0)));

                uint32_t dst = gen.dstRv->GetInteger();
                if (dst >= h)
                {
                    dst++;
                }
                uint64_t sz =
                    std::max<uint64_t>(1, static_cast<uint64_t>(g_fbWebRv->GetValue()));
                double jit = jitterRv->GetValue(0.0, 0.002);
                Simulator::Schedule(Seconds(g_trafficStart + jit) - Seconds(0), &StartFlow, h,
                                    dst, sz, 2, id);
            }
        }
    }

    /*----- run -----*/
    Simulator::Stop(Seconds(g_stopTime + 0.0001));
    std::cout << "Running until t=" << g_stopTime << "s ...\n";
    Simulator::Run();

    /*----- report -----*/
    struct stat st;
    if (stat("results", &st) != 0)
    {
        SystemPath::MakeDirectories("results");
    }
    SystemPath::MakeDirectories("results/ndp_paper");

    std::ostringstream fn;
    fn << "results/ndp_paper/fig" << g_figure << "_" << (g_isNdp ? "ndp" : "dctcp");
    if (g_figure == 23)
    {
        fn << "_conns" << conns;
    }
    fn << "_seed" << seed << ".txt";
    std::ofstream out(fn.str());

    if (g_figure == 15)
    {
        for (double f : g_probeFcts)
        {
            out << f << " " << kProbeBytes << "\n";
        }
        double serialUs = kProbeBytes * 8.0 / g_linkRateBps * 1e6;
        double rttUs = 2.0 * HopsBetween(g_probeA, g_probeB);
        double idealUs = serialUs + rttUs;
        PrintPercentiles("Fig15 probe FCT", g_probeFcts);
        std::cout << "Theoretical optimum ~" << idealUs << "us; normalized median = "
                  << (g_probeFcts.empty()
                          ? 0.0
                          : [&] {
                                std::vector<double> v = g_probeFcts;
                                std::sort(v.begin(), v.end());
                                return v[v.size() / 2] / idealUs;
                            }())
                  << "\n";
    }
    else
    {
        for (size_t i = 0; i < g_allFcts.size(); ++i)
        {
            out << g_allFcts[i] << " " << g_allSizes[i] << "\n";
        }
        PrintPercentiles("Fig23 all-flow FCT", g_allFcts);
        double dur = g_stopTime - g_trafficStart;
        double coreCap = static_cast<double>(g_coreDevices.GetN()) * g_linkRateBps * dur / 8.0;
        std::cout << "Core utilization: " << (coreCap > 0 ? 100.0 * g_coreBytes / coreCap : 0)
                  << "% (" << g_coreBytes << " bytes over " << g_coreDevices.GetN()
                  << " core links, " << dur << "s)\n";
    }
    out.close();
    std::cout << "Per-flow FCTs written to " << fn.str() << "\n";

    Simulator::Destroy();
    return 0;
}
