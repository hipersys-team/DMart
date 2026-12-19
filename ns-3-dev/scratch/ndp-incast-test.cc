/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * N-to-1 incast validation for NdpL4Protocol (NDP), reproducing the worked
 * example in Section 3.2.4 / Figure 4 of the NDP paper (see ndp-header.h
 * for the full citation): 100 senders transmit simultaneously to a single
 * receiver, 135KB each. The paper reports the last packet arriving at
 * ~11,055us, "only 2% later than the theoretical best arrival time"
 * (ideal = numSenders * flowBytes * 8 / linkRate).
 *
 *   n0 --\                                       /
 *   n1 ---\                                     /
 *    ...    ToR switch --------------------- receiver
 *   n98 --/  (NdpQueueDisc: trims                (NdpQueueDisc)
 *   n99 -/    on data-band overflow)
 *
 * An N-to-1 incast's bottleneck is always the last hop into the receiver,
 * regardless of how big the upstream topology is -- this is exactly what
 * Figure 3 of the paper itself depicts (a ToR-to-host bottleneck, not the
 * full 432-node FatTree used elsewhere in the paper's evaluation) -- so a
 * single-switch topology reproduces the dynamics this worked example is
 * actually testing, without needing to build that full topology.
 */

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/ipv4-global-routing-helper.h"
#include "ns3/ndp-l4-protocol.h"
#include "ns3/ndp-packet-sink.h"
#include "ns3/ndp-queue-disc.h"
#include "ns3/ndp-send-application.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"

#include <algorithm>
#include <sstream>
#include <vector>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("NdpIncastTest");

namespace
{
std::vector<double> g_fctUs;
uint32_t g_completed = 0;
} // namespace

void
FlowStatsCallback(uint16_t flowid,
                  double deadline,
                  double fct,
                  uint64_t flowsize,
                  double rtt,
                  uint16_t appId,
                  double minBw,
                  uint8_t type,
                  uint16_t sloid)
{
    g_fctUs.push_back(fct);
    g_completed++;
    std::cout << Simulator::Now().GetSeconds() << "s flow " << flowid << " completed: " << flowsize
              << " bytes in " << fct << " us (FCT)." << std::endl;
}

int
main(int argc, char* argv[])
{
    uint32_t numSenders = 100;
    uint64_t flowBytes = 135000; // paper Sec 3.2.4's worked example: 135KB
    std::string linkRate = "10Gbps";
    std::string delay = "5us";

    CommandLine cmd(__FILE__);
    cmd.AddValue("numSenders", "Number of simultaneous incast senders", numSenders);
    cmd.AddValue("flowBytes", "Bytes each sender transmits", flowBytes);
    cmd.AddValue("linkRate", "Access and bottleneck link rate", linkRate);
    cmd.Parse(argc, argv);

    Time::SetResolution(Time::NS);
    LogComponentEnable("NdpIncastTest", LOG_LEVEL_INFO);

    NodeContainer switchNode;
    switchNode.Create(1);
    NodeContainer senders;
    senders.Create(numSenders);
    NodeContainer receiverNode;
    receiverNode.Create(1);

    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue(linkRate));
    p2p.SetChannelAttribute("Delay", StringValue(delay));

    NetDeviceContainer senderDevices;    // sender-facing device of each access link
    NetDeviceContainer switchSideDevices; // switch-facing device of each access link
    for (uint32_t i = 0; i < numSenders; ++i)
    {
        NodeContainer pair(senders.Get(i), switchNode.Get(0));
        NetDeviceContainer link = p2p.Install(pair);
        senderDevices.Add(link.Get(0));
        switchSideDevices.Add(link.Get(1));
    }

    NodeContainer switchReceiverPair(switchNode.Get(0), receiverNode.Get(0));
    NetDeviceContainer bottleneckLink = p2p.Install(switchReceiverPair);

    // Paper Sec 3.1: ~8-packet data band, 10:1 WRR ratio. Sec 3.2.4: the
    // control band, sized with the same memory as 8 9KB data packets and
    // ~64B headers, holds ~1125 headers before it too overflows.
    Config::SetDefault("ns3::NdpQueueDisc::DataMaxPackets", UintegerValue(8));
    Config::SetDefault("ns3::NdpQueueDisc::ControlMaxPackets", UintegerValue(1125));
    Config::SetDefault("ns3::NdpQueueDisc::WrrRatio", UintegerValue(10));
    Config::SetDefault("ns3::NdpL4Protocol::ReceiverLinkRate", DataRateValue(DataRate(linkRate)));
    Config::SetDefault("ns3::NdpL4Protocol::RetransmitTimeout", TimeValue(MilliSeconds(1)));

    InternetStackHelper stack;
    stack.InstallAll();

    TrafficControlHelper tch;
    tch.SetRootQueueDisc("ns3::NdpQueueDisc");
    tch.Install(senderDevices);
    tch.Install(switchSideDevices);
    QueueDiscContainer bottleneckQdiscs = tch.Install(bottleneckLink);

    // Wire up Sec 3.2.4's return-to-sender on the switch's downlink to the
    // receiver -- the only port that actually sees contention in an N-to-1
    // incast, so the only one whose control band can overflow.
    Ptr<NdpQueueDisc> switchDownlinkQd = DynamicCast<NdpQueueDisc>(bottleneckQdiscs.Get(0));
    if (switchDownlinkQd)
    {
        switchDownlinkQd->SetSwitchIpv4(switchNode.Get(0)->GetObject<Ipv4>());
    }

    Ipv4AddressHelper address;
    uint32_t subnet = 0;
    for (uint32_t i = 0; i < numSenders; ++i)
    {
        std::ostringstream sb;
        sb << "10." << ((subnet >> 8) & 0xff) << "." << (subnet & 0xff) << ".0";
        address.SetBase(Ipv4Address(sb.str().c_str()), "255.255.255.0");
        NetDeviceContainer pairDevices;
        pairDevices.Add(senderDevices.Get(i));
        pairDevices.Add(switchSideDevices.Get(i));
        address.Assign(pairDevices);
        ++subnet;
    }
    std::ostringstream sb;
    sb << "10." << ((subnet >> 8) & 0xff) << "." << (subnet & 0xff) << ".0";
    address.SetBase(Ipv4Address(sb.str().c_str()), "255.255.255.0");
    Ipv4InterfaceContainer bottleneckIfaces = address.Assign(bottleneckLink);

    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    // NDP runs as its own L4 protocol; aggregate it on the hosts only (not
    // the switch, which just runs NdpQueueDisc on its ports).
    for (uint32_t i = 0; i < numSenders; ++i)
    {
        Ptr<NdpL4Protocol> ndp = CreateObject<NdpL4Protocol>();
        senders.Get(i)->AggregateObject(ndp);
    }
    Ptr<NdpL4Protocol> receiverNdp = CreateObject<NdpL4Protocol>();
    receiverNode.Get(0)->AggregateObject(receiverNdp);

    uint16_t port = 5000;
    InetSocketAddress receiverAddr(bottleneckIfaces.GetAddress(1), port);

    Ptr<NdpPacketSink> sink = CreateObject<NdpPacketSink>();
    sink->SetAttribute("Local", AddressValue(receiverAddr));
    sink->m_flowStart = 1.0;
    receiverNode.Get(0)->AddApplication(sink);
    sink->SetStartTime(Seconds(0.5));
    sink->SetStopTime(Seconds(10.0));

    Config::ConnectWithoutContext("/NodeList/*/ApplicationList/*/$ns3::NdpPacketSink/FlowStats",
                                  MakeCallback(&FlowStatsCallback));

    for (uint32_t i = 0; i < numSenders; ++i)
    {
        Ptr<NdpSendApplication> send = CreateObject<NdpSendApplication>();
        send->SetAttribute("Remote", AddressValue(receiverAddr));
        send->SetAttribute("MaxBytes", UintegerValue(flowBytes));
        send->m_flowid = i + 1;
        senders.Get(i)->AddApplication(send);
        send->SetStartTime(Seconds(1.0)); // every sender starts simultaneously: the incast
        send->SetStopTime(Seconds(10.0));
    }

    Simulator::Stop(Seconds(10.0));
    Simulator::Run();

    double idealUs = (static_cast<double>(numSenders) * static_cast<double>(flowBytes) * 8.0) /
                     DataRate(linkRate).GetBitRate() * 1e6;
    double lastFctUs = g_fctUs.empty() ? 0.0 : *std::max_element(g_fctUs.begin(), g_fctUs.end());
    double overheadPct = (lastFctUs - idealUs) / idealUs * 100.0;

    Ptr<QueueDisc> bottleneckQd = bottleneckQdiscs.Get(0); // the switch's downlink to the receiver
    Ptr<NdpQueueDisc> ndpQd = DynamicCast<NdpQueueDisc>(bottleneckQd);

    std::cout << "\n===== NDP incast validation (paper Sec 3.2.4 / Fig. 4) =====\n"
              << "senders: " << numSenders << ", flow size: " << flowBytes << " bytes, link: "
              << linkRate << "\n"
              << "flows completed: " << g_completed << "/" << numSenders << "\n"
              << "theoretical ideal completion time: " << idealUs << " us\n"
              << "last flow's actual completion time: " << lastFctUs << " us\n"
              << "overhead vs. ideal: " << overheadPct << "% (paper reports ~2%)\n";
    if (ndpQd)
    {
        std::cout << "packets trimmed at the bottleneck (switch downlink): " << ndpQd->GetTrimCount()
                  << "\n"
                  << "return-to-sender attempts (control band was also full): "
                  << ndpQd->GetReturnToSenderCount() << "\n"
                  << "genuinely lost (no route back / not configured): "
                  << ndpQd->GetTrulyLostCount() << "\n"
                  << "control band DropBeforeEnqueue count (direct-control-packet overflow): "
                  << ndpQd->GetStats().nTotalDroppedPacketsBeforeEnqueue << "\n";
    }
    std::cout << "==============================================================\n" << std::endl;

    Simulator::Destroy();
    return 0;
}
