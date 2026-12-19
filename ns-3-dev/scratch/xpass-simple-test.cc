/*
 * Copyright (c) 2026 MIT
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Author: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Simple sender-receiver topology to sanity-check basic functionality of
 * XPassL4Protocol (ExpressPass), mirroring the shape of the reference
 * Homa simple test.
 *
 *     10.0.1.0/24        10.0.0.0/24       10.0.2.0/24
 * n0 -------------- s0 -------------- s1 -------------- n1
 *    point-to-point    point-to-point    point-to-point
 *
 * A single flow is sent from n0 to n1. The bottleneck link's rate is set
 * low and the flow large enough that the credit rate should visibly back
 * off from its initial value before recovering, since the credit queue's
 * small buffer will start dropping excess credits under load.
 */

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/ipv4-global-routing-helper.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"
#include "ns3/xpass-l4-protocol.h"
#include "ns3/xpass-packet-sink.h"
#include "ns3/xpass-queue-disc.h"
#include "ns3/xpass-send-application.h"

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("XPassSimpleTest");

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
    std::cout << Simulator::Now().GetSeconds() << "s Flow " << flowid << " completed: " << flowsize
              << " bytes in " << fct << " us (FCT)." << std::endl;
}

void
CreditRateCallback(uint16_t txMsgId, double rateBytesPerSec)
{
    std::cout << Simulator::Now().GetSeconds() << "s txMsgId " << txMsgId
              << " credit rate: " << (rateBytesPerSec * 8.0 / 1e6) << " Mbps" << std::endl;
}

int
main(int argc, char* argv[])
{
    CommandLine cmd(__FILE__);
    cmd.Parse(argc, argv);

    Time::SetResolution(Time::NS);
    LogComponentEnable("XPassSimpleTest", LOG_LEVEL_INFO);

    /******** Create Nodes ********/
    NodeContainer switches;
    switches.Create(2);

    NodeContainer sender2switch;
    sender2switch.Add(switches.Get(0));
    sender2switch.Create(1);

    NodeContainer receiver2switch;
    receiver2switch.Add(switches.Get(1));
    receiver2switch.Create(1);

    /******** Create Channels ********/
    // Bottleneck between the two switches is deliberately slow relative to
    // the access links, so the flow's credit rate has to back off.
    PointToPointHelper accessLink;
    accessLink.SetDeviceAttribute("DataRate", StringValue("1Gbps"));
    accessLink.SetChannelAttribute("Delay", StringValue("5us"));

    PointToPointHelper bottleneckLink;
    bottleneckLink.SetDeviceAttribute("DataRate", StringValue("100Mbps"));
    bottleneckLink.SetChannelAttribute("Delay", StringValue("5us"));

    NetDeviceContainer switchDevices = bottleneckLink.Install(switches);
    NetDeviceContainer senderDevices = accessLink.Install(sender2switch);
    NetDeviceContainer receiveDevices = accessLink.Install(receiver2switch);

    /******** Install Internet Stack ********/
    // Credit rates are in CREDIT wire bytes/sec and must be scaled by the
    // credit-to-data wire-size ratio: an 84B credit triggers one 1502B data
    // packet (1500B MTU + 2B framing), so the credit share of a link is
    // 84/(84+1502) of its capacity. This is what makes credit drops at the
    // switch (not data drops) the congestion signal, as in the reference.
    const double creditRatio = 84.0 / (84.0 + 1502.0);
    auto creditRateFor = [creditRatio](const DataRate& link) {
        return DataRate(static_cast<uint64_t>(link.GetBitRate() * creditRatio));
    };

    DataRate accessRate("1Gbps");
    DataRate bottleneckRate("100Mbps");

    // Per-host ceiling: derived from the host's access link.
    Config::SetDefault("ns3::XPassL4Protocol::MaxCreditRate",
                       DataRateValue(creditRateFor(accessRate)));
    Config::SetDefault("ns3::XPassL4Protocol::RetransmitTimeout", TimeValue(MilliSeconds(20)));
    Config::SetDefault("ns3::XPassL4Protocol::CreditStopTimeout", TimeValue(MilliSeconds(2)));

    InternetStackHelper stack;
    stack.InstallAll();

    /* Traffic control: per-port credit token rate scaled to that port's
     * line rate. The bottleneck's credit band is where credits get dropped
     * when the flow requests more than the link can carry. */
    TrafficControlHelper tchBottleneck;
    tchBottleneck.SetRootQueueDisc("ns3::XPassQueueDisc",
                                   "MaxSize",
                                   StringValue("200p"),
                                   "CreditQueueMaxSize",
                                   StringValue("840B"),
                                   "CreditTokenRate",
                                   DataRateValue(creditRateFor(bottleneckRate)),
                                   "CreditBucketMaxTokens",
                                   UintegerValue(840));
    tchBottleneck.Install(switchDevices);

    TrafficControlHelper tchAccess;
    tchAccess.SetRootQueueDisc("ns3::XPassQueueDisc",
                               "MaxSize",
                               StringValue("200p"),
                               "CreditQueueMaxSize",
                               StringValue("840B"),
                               "CreditTokenRate",
                               DataRateValue(creditRateFor(accessRate)),
                               "CreditBucketMaxTokens",
                               UintegerValue(840));
    tchAccess.Install(senderDevices);
    tchAccess.Install(receiveDevices);

    Ipv4AddressHelper address;
    address.SetBase("10.0.0.0", "255.255.255.0");
    Ipv4InterfaceContainer switchIf = address.Assign(switchDevices);
    address.NewNetwork();
    Ipv4InterfaceContainer senderIf = address.Assign(senderDevices);
    address.NewNetwork();
    Ipv4InterfaceContainer receiverIf = address.Assign(receiveDevices);

    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    /* ExpressPass runs as its own L4 protocol, not on top of a socket
     * created from InternetStackHelper's defaults -- aggregate it
     * explicitly on the two end-hosts. */
    Ptr<XPassL4Protocol> senderXPass = CreateObject<XPassL4Protocol>();
    sender2switch.Get(1)->AggregateObject(senderXPass);

    Ptr<XPassL4Protocol> receiverXPass = CreateObject<XPassL4Protocol>();
    receiver2switch.Get(1)->AggregateObject(receiverXPass);

    /******** Application layer: one flow from n0 to n1 ********/
    uint16_t receiverPort = 2020;
    InetSocketAddress receiverAddr(receiverIf.GetAddress(1), receiverPort);

    Ptr<XPassPacketSink> sink = CreateObject<XPassPacketSink>();
    sink->SetAttribute("Local", AddressValue(receiverAddr));
    sink->m_flowid = 1;
    sink->m_flowStart = 1.0;
    receiver2switch.Get(1)->AddApplication(sink);
    sink->SetStartTime(Seconds(0.5));
    sink->SetStopTime(Seconds(10.0));

    Ptr<XPassSendApplication> send = CreateObject<XPassSendApplication>();
    send->SetAttribute("Remote", AddressValue(receiverAddr));
    // 1MB: long enough (~670 credits) to overflow the 10-credit bucket at the
    // bottleneck and force visible credit-loss-driven back-off.
    send->SetAttribute("MaxBytes", UintegerValue(1000000));
    send->m_flowid = 1;
    sender2switch.Get(1)->AddApplication(send);
    send->SetStartTime(Seconds(1.0));
    send->SetStopTime(Seconds(10.0));

    Config::ConnectWithoutContext("/NodeList/*/ApplicationList/*/$ns3::XPassPacketSink/FlowStats",
                                  MakeCallback(&FlowStatsCallback));
    Config::ConnectWithoutContext("/NodeList/*/$ns3::XPassL4Protocol/CreditRate",
                                  MakeCallback(&CreditRateCallback));

    Simulator::Stop(Seconds(10.0));
    Simulator::Run();
    Simulator::Destroy();
    return 0;
}
