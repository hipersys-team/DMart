/*
 * Copyright (c) 2019 NITK Surathkal
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 */

// Network topology - Fat Tree

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"
#include "ns3/nstime.h"
#include "ns3/config-store-module.h"
#include "ns3/edf-bid-predictor.h"
#include "ns3/bid-registrar.h"
#include "ns3/coflow-bid-predictor.h"
#include "ns3/rng-seed-manager.h"
#include "ns3/homa-l4-protocol.h"
#include "ns3/homa-send-application.h"
#include "ns3/homa-packet-sink.h"
#include "ns3/xpass-l4-protocol.h"
#include "ns3/xpass-queue-disc.h"
#include "ns3/xpass-send-application.h"
#include "ns3/xpass-packet-sink.h"
#include "ns3/ndp-l4-protocol.h"
#include "ns3/ndp-queue-disc.h"
#include "ns3/ndp-send-application.h"
#include "ns3/ndp-packet-sink.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <unordered_set>

using namespace ns3;
std::string dir = "results";
Time stopTime = Seconds(10);

uint32_t fltype = 0;
uint32_t sltype = 1;
uint32_t dltype = 2;
uint32_t cltype = 3;
uint32_t bltype = 4;

// When 1, main-loop flow sizes / types / deadlines / slo ids come from
// scripts/slo_targets.csv (same rows bid_dp.py --mode slo consumes).
// A slot is 10 us of serialization at link_capacity.
uint32_t slo_test = 0;	// 1 = add the explicit-SLO flows of scripts/slo_targets.csv (Fig 11); the runners set it

struct SloTarget
{
    uint32_t slo_id{0};
    uint32_t slo_type{1};     // 1 SRPT, 2 deadline, 3 min-bw
    uint32_t size_slots{1};
    uint32_t slack_slots{0};  // type 2 only
    double target{0};         // slowdown / deadline-met Q / min-bw
};

std::vector<SloTarget> slo_targets;

static const SloTarget*
LookupSlo(uint16_t sloid)
{
    if (sloid == 0)
    {
        return nullptr;
    }
    for (const auto& spec : slo_targets)
    {
        if (spec.slo_id == sloid)
        {
            return &spec;
        }
    }
    return nullptr;
}

static bool
LoadSloTargets(const std::string& path)
{
    slo_targets.clear();
    std::ifstream in(path);
    if (!in.is_open())
    {
        in.clear();
        in.open("ns-3-dev/" + path);
    }
    if (!in.is_open())
    {
        std::cerr << "slo_test=1 but could not open " << path << "\n";
        return false;
    }
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::vector<std::string> part;
        std::stringstream ss(line);
        std::string tok;
        while (std::getline(ss, tok, ','))
        {
            part.push_back(tok);
        }
        if (part.size() < 3)
        {
            continue;
        }
        SloTarget spec;
        spec.slo_id = static_cast<uint32_t>(std::stoul(part[0]));
        spec.slo_type = static_cast<uint32_t>(std::stoul(part[1]));
        if (spec.slo_type == 1)
        {
            // id,1,size,slowdown
            spec.size_slots = static_cast<uint32_t>(std::stoul(part[2]));
            spec.target = std::stod(part[3]);
        }
        else if (spec.slo_type == 2)
        {
            // id,2,size,slack,target_q
            spec.size_slots = static_cast<uint32_t>(std::stoul(part[2]));
            spec.slack_slots = (part.size() >= 4) ? static_cast<uint32_t>(std::stoul(part[3])) : 0;
            spec.target = (part.size() >= 5) ? std::stod(part[4]) : 1.0;
        }
        else if (spec.slo_type == 3)
        {
            // id,3,size,bw or the legacy id,3,bw.
            if (part.size() >= 4)
            {
                spec.size_slots = static_cast<uint32_t>(std::stoul(part[2]));
                spec.target = std::stod(part[3]);
            }
            else
            {
                spec.size_slots = 30;
                spec.target = std::stod(part[2]);
            }
        }
        else
        {
            continue;
        }
        if (spec.size_slots < 1)
        {
            spec.size_slots = 1;
        }
        slo_targets.push_back(spec);
    }
    std::cout << "Loaded " << slo_targets.size() << " SLO targets from " << path << "\n";
    return !slo_targets.empty();
}

// Per-class market budgets in dollars PER AUCTION SLOT; the socket multiplies
// by the flow's size in slots to get its total budget. Entitlement is the only
// channel that makes a declared urgency credible, so classes whose valuations
// live on different scales (missing a deadline vs. stalling a mouse one slot)
// need different rates; a uniform rate lets any flow claim any urgency.
// 0 means "inherit --flow_budget".
double budget_fl = 0; // fairness / min-bandwidth
double budget_sl = 0; // SRPT / short
double budget_dl = 0; // deadline
double budget_cl = 0; // coflow

static double
ClassBudget(uint32_t ftype, double dflt)
{
    double b = 0;
    switch (ftype)
    {
    case 0: b = budget_fl; break;
    case 1: b = budget_sl; break;
    case 2: b = budget_dl; break;
    case 3: b = budget_cl; break;
    default: b = 0; break; // best-effort: no class override
    }
    return (b > 0) ? b : dflt;
}

bool conc_cflows = true;
bool rto_backoff = true;	// see --rto_backoff
uint32_t segmentSize = 1436;
double link_capacity = 50000;

static uint64_t
SlotsToBytes(uint32_t slots)
{
    // link_capacity is Mbps; 10 us * (Mbps * 1e6 bit/s) / 8 = 1.25 * Mbps bytes
    double bytes = static_cast<double>(slots) * link_capacity * 1.25;
    return static_cast<uint64_t>(std::max(1.0, bytes));
}

double avg_FCT = 0;	
double avg_raw_FCT = 0;
uint32_t num_finished = 0;
uint32_t goffset = 2;
uint32_t num_clients = 10;
uint32_t num_coflows = 0;
uint32_t num_noted = 0;
std::vector<uint32_t> BytesSent; 
std::vector<uint32_t> IndexSent; 
std::vector<uint32_t> finished; 
Time throughputInterval = MicroSeconds(20);
uint32_t start_ind = 0;
uint32_t end_ind = 10000;
double max_fs = 0;
double min_fs = 10000000000;
uint32_t mmode = 1;
uint32_t num_noted_dl= 0;
uint32_t num_flows_per_coflow = 40;

uint32_t num_dl_clients = 0;
uint32_t in_check_dl_flows = 1;

uint32_t curr_dl_fid = 0;
bool isRunning = false;

uint32_t num_tot_clients = num_clients + num_dl_clients;

uint32_t dl_fid = num_clients+1;
uint32_t num_noted_coflows = 0;

std::string socketFactory = "ns3::TcpSocketFactory";
std::vector<uint32_t> dl_index;
AsciiTraceHelper asciiTraceHelper;

Ptr<OutputStreamWrapper> streampd0;
Ptr<OutputStreamWrapper> streamnew;
Ptr<OutputStreamWrapper> streamai;
Ptr<OutputStreamWrapper> streambid;
Ptr<OutputStreamWrapper> streamtype;
Ptr<OutputStreamWrapper> streamcftrace;
Ptr<OutputStreamWrapper> streamfstrace;
Ptr<OutputStreamWrapper> ThroughputStream;
Ptr<OutputStreamWrapper> streampayments;

Ptr<Node> dl_src_node;
Ptr<Node> dl_dst_node;
ApplicationContainer sourceApps;
ApplicationContainer sinkApps;
ApplicationContainer homaSinkApps; // Homa/ExpressPass sinks start before the first flow

std::vector<uint32_t> m_cfid;
std::vector<uint32_t> m_corder;

std::vector<ApplicationContainer> extra_dl_apps;
std::vector<ApplicationContainer> extra_dl_sinks;
Ptr<EmpiricalRandomVariable> flowSizeRv_ws = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_dm = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_lg = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_cl = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_fr = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_dl = CreateObject<EmpiricalRandomVariable>();
Ptr<EmpiricalRandomVariable> flowSizeRv_bl = CreateObject<EmpiricalRandomVariable>();

std::vector<uint32_t> value;
std::vector<double> metric;

std::vector<double> cflow_btlnk_fs;

std::vector<uint16_t> noted_aid;
std::vector<uint32_t> noted_payment_fid;
std::vector<double>   noted_payment_val;      // last known agg_payment/win_count per probe flow
std::vector<double>   noted_payment_fct_val;  // last known fct per probe flow
std::vector<double>   noted_payment_dl_val;  // last known fct per probe flow
std::vector<std::vector<double>> norm_FCT;
std::vector<std::vector<double>> raw_FCT;
std::vector<std::vector<uint16_t>> noted_type;
std::vector<std::vector<uint16_t>> noted_sloid;
std::vector<std::vector<double>> noted_dl;
std::vector<std::vector<double>> noted_bw;
std::vector<std::vector<uint16_t>> noted_fid;

double testflow_payment = 0;
uint32_t testflow_count = 0;
double testflow_fct = 0;
double testdl_met = 0;


// ---- Fixed-size probe flow parameters (edit these two values) ----
double   fixed_flow_prob = 0;       // probability of injecting a probe flow each iteration
uint64_t fixed_flow_size = 500000;   // size of the probe flow in bytes

NS_LOG_COMPONENT_DEFINE("MarketSimulatorFattree");

// Function forward declarations
double LoadCdfFromFile (std::string filename, Ptr<EmpiricalRandomVariable> rv);
static void CwndChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t oldCwnd, uint32_t newCwnd);
static void StateChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, TcpSocketState::TcpCongState_t oldValue, TcpSocketState::TcpCongState_t newValue);
static void RTTchange(Ptr<OutputStreamWrapper> stream, uint16_t flow, Time oldValue, Time newValue);
static void TarChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t target_rate);
static void DropAtQueue(Ptr<OutputStreamWrapper> stream, Ptr<const QueueDiscItem> item);
void TraceCwnd(Ptr<BulkSendApplication> bs_ptr, uint64_t flowsize, uint16_t flowid, Ptr<OutputStreamWrapper> stream);
void TraceTargetRate(Ptr<BulkSendApplication> bs_ptr, uint16_t flowid, Ptr<OutputStreamWrapper> stream);
static void PaymentsChange(Ptr<OutputStreamWrapper> stream, uint16_t fid, uint32_t fsn, uint32_t agg_payment, uint32_t win_count, double fct, double dl);
void TracePayments(Ptr<BulkSendApplication> bs_ptr, uint16_t fid, uint32_t fsn, Ptr<OutputStreamWrapper> stream);
void AuctionStatusTrace(Ptr<OutputStreamWrapper> stream, uint32_t maxbid, uint32_t price, uint16_t maxfid, uint32_t rmaxbid, uint32_t rsecondmaxbid, uint16_t rmaxfid, uint16_t rsecondmaxfid);
void TraceThroughput(Ptr<OutputStreamWrapper> ofStream, Time tputInterval);
void TraceTx(uint32_t flowid, Ptr<const Packet> packet, const TcpHeader& header, Ptr<const TcpSocketBase> socketbs);
void TracePktTransfer(Ptr<BulkSendApplication> bs_ptr, uint32_t flowID);
void InstallAndScheduleNextFlow(double st);
void FlowMetricTrace(Ptr<OutputStreamWrapper> stream, uint16_t flowid, double deadline, double fct, uint64_t flowsize, double rtt, uint16_t app_id, double min_bw, uint8_t type, uint16_t sloid);

// Function to read the CDF from a file and populate an EmpiricalRandomVariable
double
LoadCdfFromFile (std::string filename, Ptr<EmpiricalRandomVariable> rv)
{
    double meanfs = 0;
    std::ifstream file (filename.c_str ());
    if (!file.is_open ())
    {
        NS_FATAL_ERROR ("Could not open CDF file: " << filename);
    }

    std::string line;
    double value;
    double cdf;
    double oldcdf = 0;
    while (std::getline (file, line))
    {
        // Skip comment lines and empty lines
        if (line.empty () || line[0] == '#')
        {
            continue;
        }

        // Use a stringstream to parse the line
        std::stringstream ss(line);
        std::string token;


        // Read the value (Flowsize)
        if (std::getline(ss, token, ','))
        {
            value = std::stod(token);
	    max_fs = std::max<double>(value, max_fs);
	    min_fs = std::min<double>(value, min_fs);
        }
        else
        {
            NS_FATAL_ERROR ("Invalid format in CDF file: " << line);
        }

        // Read the cumulative probability (CDF)
        if (std::getline(ss, token, ','))
        {
            cdf = std::stod(token);
        }
        else
        {
            NS_FATAL_ERROR ("Invalid format in CDF file: " << line);
        }

        // Add the point to the EmpiricalRandomVariable's CDF
        rv->CDF(value, cdf);
	// Compute the mean
	meanfs += (cdf - oldcdf)*value;
	oldcdf = cdf;
    }

    file.close ();

    //NS_LOG_INFO ("Successfully loaded CDF from file: " << filename);
    return meanfs;
}


void LoadCflowOrdering()
{
       std::string filePath = "cflow_order.csv";
       std::ifstream file (filePath.c_str ());
       if (!file.is_open ())
       {
           NS_FATAL_ERROR ("Could not open cflow order file: " << filePath);
       }

       std::string line;
       double cfid;
       double order;
       while (std::getline (file, line))
       {
           // Skip comment lines and empty lines
           if (line.empty () || line[0] == '#')
           {
               continue;
           }

           // Use a stringstream to parse the line
           std::stringstream ss(line);
           std::string token;


           // Read the value (Flowsize)
           if (std::getline(ss, token, ','))
           {
               cfid = std::stod(token);
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in Bid-CDF file: " << line);
           }

           // Read the cumulative probability (CDF)
           if (std::getline(ss, token, ','))
           {
               order = std::stod(token);
           }
           else
           {
               NS_FATAL_ERROR ("Invalid format in CDF file: " << line);
           }

           m_cfid.push_back(cfid);
           m_corder.push_back(order);

       }

       file.close ();
}


// Function to trace change in cwnd at n0
static void
CwndChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t oldCwnd, uint32_t newCwnd)
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " Flow: " << flow << " CWND: " << newCwnd / segmentSize << std::endl;
}

static void
MaxBidTrace(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint16_t maxbid)
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " Flow: " << flow << " MAXBID: " << maxbid << std::endl;
}

// Function to trace change in congestion state at n0
static void
StateChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, TcpSocketState::TcpCongState_t oldValue, TcpSocketState::TcpCongState_t newValue)
{
    uint32_t oldv, newv;
    switch (oldValue)
    {
        case ns3::TcpSocketState::TcpCongState_t::CA_OPEN:       oldv = 1; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_DISORDER:   oldv = 2; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_CWR:        oldv = 3; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_RECOVERY:   oldv = 4; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_LOSS:       oldv = 5; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_LAST_STATE: oldv = 6; break; // Should ideally not be reached for actual states
        default:            oldv = 32;
    }

    switch (newValue)
    {
        case ns3::TcpSocketState::TcpCongState_t::CA_OPEN:       newv = 1; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_DISORDER:   newv = 2; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_CWR:        newv = 3; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_RECOVERY:   newv = 4; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_LOSS:       newv = 5; break;
        case ns3::TcpSocketState::TcpCongState_t::CA_LAST_STATE: newv = 6; break; // Should ideally not be reached for actual states
        default:            newv = 32;
    }


    *stream->GetStream() << Simulator::Now().GetSeconds() << " Flow: " << flow << " New State: " << newv <<" Old State : " << oldv << std::endl;
}

// Function to trace RTT at n0
static void
RTTchange(Ptr<OutputStreamWrapper> stream, uint16_t flow, Time oldValue, Time newValue)
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " Flow: " << flow <<" RTT: " << newValue.GetMicroSeconds() << std::endl;
}


// Function to trace change in target_rate at each node
static void
TarChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t target_rate)
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " Flow: " << flow << " target_rate: " << target_rate << std::endl;
}


// Function to calculate drops in a particular Queue
static void
DropAtQueue(Ptr<OutputStreamWrapper> stream, Ptr<const QueueDiscItem> item)
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " 1" << std::endl;
}

// Trace Function for cwnd
void
TraceCwnd(Ptr<BulkSendApplication> bs_ptr, uint64_t flowsize, uint16_t flowid, Ptr<OutputStreamWrapper> stream)
{
    Ptr<Socket> sock = bs_ptr->GetSocket();
    Ptr<TcpSocketBase> tcp = sock->GetObject<TcpSocketBase>();


    tcp->TraceConnectWithoutContext("CongestionWindow", MakeBoundCallback(&CwndChange, stream, flowid));
    tcp->TraceConnectWithoutContext("LastRTT", MakeBoundCallback(&RTTchange, stream, flowid));
    tcp->TraceConnectWithoutContext("CongState", MakeBoundCallback(&StateChange, stream, flowid));
    tcp->TraceConnectWithoutContext("FlowStats",  MakeBoundCallback(&FlowMetricTrace, stream));
    tcp->TraceConnectWithoutContext("MaxBid",  MakeBoundCallback(&MaxBidTrace, stream, flowid));


}

// Trace Function for Additive Increase
void
TraceTargetRate(Ptr<BulkSendApplication> bs_ptr, uint16_t flowid, Ptr<OutputStreamWrapper> stream)
{
    Ptr<Socket> sock = bs_ptr->GetSocket();
    Ptr<TcpSocketBase> tcp = sock->GetObject<TcpSocketBase>();

    Ptr<TcpCongestionOps> ops = tcp->GetCongestionControl();
    Ptr<TcpLinuxReno> market  = DynamicCast<TcpLinuxReno>(ops);


    if (market) {
    	market->TraceConnectWithoutContext("TargetRate",  MakeBoundCallback(&TarChange, stream, flowid));
    }

}

// Callback fired by TcpSocketBase::m_PaymentsTrace (agg_payment, win_count)
static void
PaymentsChange(Ptr<OutputStreamWrapper> stream, uint16_t fid, uint32_t fsn, uint32_t agg_payment, uint32_t win_count, double fct, double dl)
{
    double new_pay = static_cast<double>(agg_payment * 1.0 / win_count);
    double dl_res = 0;
    if (fct < dl)
	dl_res = 1;

    auto it = std::find(noted_payment_fid.begin(), noted_payment_fid.end(), fid);

    if (it != noted_payment_fid.end())
    {
        // Flow seen before — subtract old contribution and replace with latest values
        int ind = std::distance(noted_payment_fid.begin(), it);
        testflow_payment -= noted_payment_val[ind];
        testflow_fct     -= noted_payment_fct_val[ind];
        testdl_met     -= noted_payment_dl_val[ind];
        noted_payment_val[ind]     = new_pay;
        noted_payment_fct_val[ind] = fct;
        noted_payment_dl_val[ind] = dl_res;
    }
    else
    {
        // First time seeing this flow — register it
        noted_payment_fid.push_back(fid);
        noted_payment_val.push_back(new_pay);
        noted_payment_fct_val.push_back(fct);
        noted_payment_dl_val.push_back(dl_res);
    }

    // Always accumulate the latest values into the globals
    testflow_payment += new_pay;
    testflow_fct     += fct;
    testdl_met 	     += dl_res;

    *stream->GetStream() << Simulator::Now().GetSeconds()
                         << " Flowid: " << fid
                         << " FSN: " << fsn
                         << " AggPayment: " << agg_payment
                         << " WinCount: " << win_count
			 << " DL : " << dl
                         << std::endl;
}

// Connector: attach the Payments trace to a specific BulkSendApplication's socket
void
TracePayments(Ptr<BulkSendApplication> bs_ptr, uint16_t fid, uint32_t fsn, Ptr<OutputStreamWrapper> stream)
{
    Ptr<Socket> sock = bs_ptr->GetSocket();
    Ptr<TcpSocketBase> tcp = sock->GetObject<TcpSocketBase>();
    tcp->TraceConnectWithoutContext("PaymentStats", MakeBoundCallback(&PaymentsChange, stream, fid, fsn));
}

// Homa analog of PaymentsChange for probe flows: fed by HomaPacketSink's
// FlowStats trace. There are no payments in Homa, so only FCT/deadline
// metrics are accumulated (payment is recorded as 0).
static void
HomaProbeStats(Ptr<OutputStreamWrapper> stream, uint16_t fid, double dl, double fct,
               uint64_t flowsize, double rtt, uint16_t aid, double min_bw, uint8_t type, uint16_t sloid)
{
    double dl_res = 0;
    if (fct < dl)
	dl_res = 1;

    testflow_fct += fct;
    testdl_met  += dl_res;

    *stream->GetStream() << Simulator::Now().GetSeconds()
                         << " Flowid: " << fid
                         << " FSN: 0"
                         << " AggPayment: 0"
                         << " WinCount: 1"
			 << " DL : " << dl
                         << std::endl;
}

void
AuctionStatusTrace(Ptr<OutputStreamWrapper> stream, uint32_t maxbid, uint32_t price, uint16_t maxfid, uint32_t rmaxbid, uint32_t rsecondmaxbid, uint16_t rmaxfid, uint16_t rsecondmaxfid) 
{
    *stream->GetStream() << Simulator::Now().GetSeconds() << " MaxBid: " << maxbid << " SecondMaxBid: " << price << " RunningMaxBid: " << rmaxbid << " RunningSecondMaxBid: " << rsecondmaxbid << " MaxFid: " << maxfid << " RunningMaxFid: " << rmaxfid << " RunningSecondMaxFid: " << rsecondmaxfid << "\n"; 
}


void
TraceThroughput(Ptr<OutputStreamWrapper> ofStream, Time tputInterval)
{
    //std::cout<<"Inside TRTPUT \n";

    for (uint32_t i = 0; i < BytesSent.size(); i++)
    {
	//std::cout<<"Node : " << IndexSent[i] << " BytesSent : " << BytesSent[i] << "\n";
	if (finished[i] == 0) {
        	*ofStream->GetStream() <<  Simulator::Now().GetSeconds() << " Node " << IndexSent[i] << " Throughput "
                  << BytesSent[i] * 8 / tputInterval.GetSeconds() / 1e6 << std::endl;
    		BytesSent[i] = 0;
	}
    }
    Simulator::Schedule(tputInterval, &TraceThroughput, ofStream, tputInterval);
}


void
TraceTx(uint32_t flowid, Ptr<const Packet> packet, const TcpHeader& header, Ptr<const TcpSocketBase> socketbs)
{
    uint32_t ind = 0;
    auto it = std::find(IndexSent.begin(), IndexSent.end(), flowid);
    if (it != IndexSent.end()) {
	//std::cout<<"Shit-1 \n";
    	ind = std::distance(IndexSent.begin(), it);
    	BytesSent[ind] += packet->GetSize();
    }
    else {
	//std::cout<<"Shit-2 \n";
	BytesSent.push_back(0);
	IndexSent.push_back(flowid);
	finished.push_back(0);
    }
    //std::cout<<"TRACETPUT : " << ind << " " << BytesSent[ind] << "\n";

}

void
TracePktTransfer(Ptr<BulkSendApplication> bs_ptr, uint32_t flowID)
{
    Ptr<Socket> sock = bs_ptr->GetSocket();
    Ptr<TcpSocketBase> tcp = sock->GetObject<TcpSocketBase>();

    tcp->TraceConnectWithoutContext("Tx",  MakeBoundCallback(&TraceTx, flowID));

}




void
FlowMetricTrace(Ptr<OutputStreamWrapper> stream, uint16_t flowid, double deadline, double fct, uint64_t flowsize, double rtt, uint16_t app_id, double min_bw, uint8_t type, uint16_t sloid) 
{
 	double num_pkts = std::ceil(static_cast<double>(flowsize) / segmentSize);
	double num_hops = rtt/2;
	double total_bytes = (num_pkts + num_hops -1)*1500;
	double ideal_fct = rtt + static_cast<double>(8.0*total_bytes/link_capacity);
	std::cout<<"AppID : " << app_id << " FlowMetric ID : " << flowid << " SLO ID : " << sloid << " flowsize : " << flowsize << " num_pkts : " << num_pkts << "  FCT : " << fct << " RTT : " << rtt << " Ideal FCT : " << ideal_fct << " \n";
	double normfct = fct/ideal_fct;


	auto it = std::find(noted_aid.begin(), noted_aid.end(), app_id);
	
	// The application is already noted
	if(it != noted_aid.end())
	{
		// Find flow id
		int ind = std::distance(noted_aid.begin(), it);
		auto iy =  std::find(noted_fid[ind].begin(), noted_fid[ind].end(), flowid);
		if (iy != noted_fid[ind].end())	
		{
			
		}
		else
		{
			noted_fid[ind].push_back(flowid);
			raw_FCT[ind].push_back(fct);
			noted_dl[ind].push_back(deadline);	
			noted_type[ind].push_back(type);
			noted_sloid[ind].push_back(sloid);
			norm_FCT[ind].push_back(normfct);
			noted_bw[ind].push_back(min_bw);

			num_finished++;
		}
		
	}
	else
	{
		noted_aid.push_back(app_id);
		std::vector<uint16_t> newfid = {flowid};
		std::vector<double> newfct = {fct};
		std::vector<double> newnfct = {normfct};
		std::vector<double> newdl = {deadline};
		std::vector<double> newbw = {min_bw};
		std::vector<uint16_t> newtype = {type};
		std::vector<uint16_t> newslo = {sloid};

		noted_fid.push_back(newfid);
		raw_FCT.push_back(newfct);
		norm_FCT.push_back(newnfct);
		noted_dl.push_back(newdl);
		noted_bw.push_back(newbw);
		noted_type.push_back(newtype);
		noted_sloid.push_back(newslo);
		
		num_finished++;
		
	}

}


int
main(int argc, char* argv[])
{
    uint32_t stream = 1;
    // Portgas D. Ace
    double load = 2.0;
    uint32_t pfabric_test = 1;
    uint32_t queue_type = 0;	// 0-FIFO, 1-PIFO
    double ecn_thresh  = 8;
    uint32_t seed = 787;
    uint32_t num_bursts = 1;

    double sl_percent = 1;
    double dl_percent = 0;
    double cl_percent = 0;
    double fl_percent = 0;
    double bl_percent = 1.0 - sl_percent - dl_percent - cl_percent - fl_percent;

    double short_percent = 1.0;
    double flow_budget = 1;
    uint32_t debug_prints = 0;
    uint32_t is_burst = 0;
    uint32_t is_hp = 0;
    double stop = 10;

    std::string tcpTypeId = "ns3::TcpMarket";
    std::string qdiscTypeId = "ns3::MarketQueueDisc";
    bool is_homa = false;
    bool is_xpass = false;
    bool is_ndp = false;

    CommandLine cmd;
    cmd.AddValue ("test_type", "Which test to run? pfabric, fair-share or Market", pfabric_test);
    cmd.AddValue ("queue_type", "Which queue to use for market? FIFO or PIFO", queue_type);
    uint32_t enable_traces = 0;
    cmd.AddValue ("seed", "Starting Seed", seed);
    cmd.AddValue ("outdir", "Directory for per-run traces (AITraces/, queueTraces/, ...); default results/", dir);
    cmd.AddValue ("traces", "1 = also write per-node throughput traces to results/TputTraces (large files, slow); 0 = metrics only", enable_traces);
    cmd.AddValue ("rto_backoff", "For the non-DMart TCP variants: 1 = double the retransmit timeout after every consecutive timeout (RFC 6298, default); 0 = fixed 200us timeout, as in the pFabric simulations. DMart senders always use the fixed timeout.", rto_backoff);
    cmd.AddValue ("conc_cflows", "1 = the flows of a coflow share a few source and destination hosts (default); 0 = every flow of a coflow picks independent random hosts (the setting of the paper's Fig 10 / Fig 20 runs)", conc_cflows);
    cmd.AddValue ("load", "Per-host offered load", load);
    cmd.AddValue ("dl", "Fraction of deadline traffic", dl_percent);
    cmd.AddValue ("cl", "Fraction of coflow traffic", cl_percent);
    cmd.AddValue ("sl", "Fraction of coflow traffic", sl_percent);
    cmd.AddValue ("sh", "Fraction of short traffic", short_percent);
    cmd.AddValue ("fl", "Fraction of fairness traffic", fl_percent);
    cmd.AddValue ("burst", "Add a burst", is_burst);
    cmd.AddValue ("hotspot", "Add a hotspot", is_hp);
    cmd.AddValue ("stop", "stoptime", stop);
    cmd.AddValue ("num_flows", "Number of main traffic flows to generate", num_clients);
    cmd.AddValue ("flow_budget", "Per-flow market budget; 0 = legacy single bid table", flow_budget);
    cmd.AddValue ("budget_sl", "Per-flow budget for SRPT/short flows; 0 = use flow_budget", budget_sl);
    cmd.AddValue ("budget_dl", "Per-flow budget for deadline flows; 0 = use flow_budget", budget_dl);
    cmd.AddValue ("budget_cl", "Per-flow budget for coflow flows; 0 = use flow_budget", budget_cl);
    cmd.AddValue ("budget_fl", "Per-flow budget for fairness flows; 0 = use flow_budget", budget_fl);
    cmd.AddValue ("debug", "Keep verbose stdout prints during the run", debug_prints);
    cmd.AddValue ("num_bursts", "Number of bursts (rounds) of num_flows flows each; the run generates num_flows x num_bursts flows in total", num_bursts);
    cmd.AddValue ("slo_test", "If 1, generate flows from scripts/slo_targets.csv", slo_test);
    cmd.Parse (argc, argv);

    if (slo_test == 1)
    {
        if (!LoadSloTargets("scripts/slo_targets.csv"))
        {
            NS_FATAL_ERROR("slo_test=1 requires a readable scripts/slo_targets.csv");
        }
    }

    if (flow_budget > 0)
    {
	Config::SetDefault("ns3::TcpSocketBase::FlowBudget", DoubleValue(flow_budget));
    }

    if (!debug_prints)
    {
	// Silence all setup/market/bidder stdout chatter; std::cout is
	// re-enabled right after Simulator::Run() so the per-flow metric
	// lines and summaries still reach the log. NS_LOG (stderr) and
	// file-stream trace dumps are unaffected.
	std::cout.setstate(std::ios_base::failbit);
    }
  

    stopTime = Seconds(stop);
    ns3::RngSeedManager::SetSeed(seed); // Sets a different seed

    //LogComponentEnable("EventImpl", LOG_LEVEL_ALL);   // Shows event creation/destruction 
    switch(pfabric_test)
    {
    case 0:
	// Reno
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
	tcpTypeId = "ns3::TcpNewReno";
    	qdiscTypeId = "ns3::FifoQueueDisc";
	std::cout<<"Test type is " << pfabric_test<<" PReparing for RENO \n";
	break;
    case 1:
	// pFabric
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
    	tcpTypeId = "ns3::TcpLinuxReno";
    	qdiscTypeId = "ns3::pFabricQueueDisc";
	Config::SetDefault("ns3::TcpLinuxReno::NumPriority", UintegerValue(100));
	std::cout<<"Test type is " << pfabric_test<<" PReparing for PFABRIC \n";
	break;
    case 2:
	// Market
        sltype = 1;
	cltype = 3;
	dltype = 2;
	fltype = 0;
	bltype = 4;
    	tcpTypeId = "ns3::TcpMarket";
	if (queue_type == 0)
	{
    		qdiscTypeId = "ns3::MarketQueueDisc";
		Config::SetDefault("ns3::TcpMarket::PifoQueue", BooleanValue(false));
	}
	else
	{
    		qdiscTypeId = "ns3::MarketQueueDiscWithPriority";
		Config::SetDefault("ns3::TcpMarket::PifoQueue", BooleanValue(true));
	}
	
	std::cout<<"Test type is " << pfabric_test<<" PReparing for MARKET \n";
	break;
    case 3:
	// D2tcp
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
	tcpTypeId = "ns3::TcpDctcp";
	qdiscTypeId = "ns3::RedQueueDisc";
    	Config::SetDefault("ns3::RedQueueDisc::UseEcn", BooleanValue(true));
    	Config::SetDefault("ns3::RedQueueDisc::UseHardDrop", BooleanValue(false));
    	Config::SetDefault("ns3::RedQueueDisc::MeanPktSize", UintegerValue(1436));
    	Config::SetDefault("ns3::RedQueueDisc::QW", DoubleValue(1));
	Config::SetDefault("ns3::TcpSocketBase::UseEcn", EnumValue(TcpSocketState::On));
	break;
    case 4:
	// Dctcp
        sltype = 1;
	cltype = 1;
	dltype = 1;
	tcpTypeId = "ns3::TcpDctcp";
	qdiscTypeId = "ns3::RedQueueDisc";
    	Config::SetDefault("ns3::TcpDctcp::D2tcp", BooleanValue(false));
    	Config::SetDefault("ns3::RedQueueDisc::UseEcn", BooleanValue(true));
    	Config::SetDefault("ns3::RedQueueDisc::UseHardDrop", BooleanValue(false));
    	Config::SetDefault("ns3::RedQueueDisc::MeanPktSize", UintegerValue(1436));
    	Config::SetDefault("ns3::RedQueueDisc::QW", DoubleValue(1));
	Config::SetDefault("ns3::TcpSocketBase::UseEcn", EnumValue(TcpSocketState::On));
	break;
    case 5:
	// pFabric with limited priorities
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
    	tcpTypeId = "ns3::TcpLinuxReno";
    	qdiscTypeId = "ns3::CusPrioQueueDisc";
	Config::SetDefault("ns3::TcpLinuxReno::NumPriority", UintegerValue(8));
	Config::SetDefault("ns3::CusPrioQueueDisc::NumQueues", UintegerValue(8));

	std::cout<<"Test type is " << pfabric_test<<" PReparing for limited priority queueing \n";
	break;
    case 6:
	// Sincronia
        sltype = 3;
	cltype = 3;
	dltype = 3;
	fltype = 3;
	bltype = 3;
	tcpTypeId = "ns3::TcpLinuxReno";
	qdiscTypeId = "ns3::pFabricQueueDisc";
	// Load sincronia global coflow ordering
	
	std::cout<<"Test type is " << pfabric_test<<" PReparing for Sincronia \n";
	break;

    case 7:
	// Homa (receiver-driven, SRPT-like message transport)
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
	is_homa = true;
	qdiscTypeId = "ns3::PfifoHomaQueueDisc";
	tcpTypeId = "ns3::TcpNewReno"; // Unused: flows run over HomaL4Protocol
	// 8 strict-priority bands selected by the IP TOS byte set by Homa
	Config::SetDefault("ns3::PfifoHomaQueueDisc::NumBands", UintegerValue(8));
	// BDP: ~10us RTT at 50Gbps = 62.5KB = ~42 packets of 1460B payload
	Config::SetDefault("ns3::HomaL4Protocol::RttPackets", UintegerValue(42));
	Config::SetDefault("ns3::HomaL4Protocol::NumTotalPrioBands", UintegerValue(8));
	Config::SetDefault("ns3::HomaL4Protocol::NumUnschedPrioBands", UintegerValue(2));
	Config::SetDefault("ns3::HomaL4Protocol::OvercommitLevel", UintegerValue(6));
	// Default timeouts (1ms/10ms) are far too coarse for us-scale FCTs
	Config::SetDefault("ns3::HomaL4Protocol::InbndRtxTimeout", TimeValue(MicroSeconds(100)));
	// Match the TCP variants' 200us loss-recovery timeout.
	Config::SetDefault("ns3::HomaL4Protocol::OutbndRtxTimeout", TimeValue(MicroSeconds(200)));
	std::cout<<"Test type is " << pfabric_test<<" PReparing for HOMA \n";
	break;

    case 8:
	// ExpressPass (receiver-driven, credit-based congestion control)
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
	is_xpass = true;
	qdiscTypeId = "ns3::XPassQueueDisc";
	tcpTypeId = "ns3::TcpNewReno"; // Unused: flows run over XPassL4Protocol
	// Credit rates are in CREDIT wire bytes/s: an 84B credit triggers one
	// 1502B data packet (1500B MTU + 2B framing), so credits may use at
	// most 84/(84+1502) of a link. Host ceiling from the access link rate
	// (link_capacity is in Mbps); per-port switch token rates are set
	// after the queue discs are installed.
	Config::SetDefault("ns3::XPassL4Protocol::MaxCreditRate",
	                   DataRateValue(DataRate(static_cast<uint64_t>(
	                       link_capacity * 1e6 * 84.0 / (84.0 + 1502.0)))));
	// Default timeouts (100ms/2ms) are far too coarse for us-scale FCTs
	Config::SetDefault("ns3::XPassL4Protocol::RetransmitTimeout", TimeValue(MicroSeconds(100)));
	Config::SetDefault("ns3::XPassL4Protocol::CreditStopTimeout", TimeValue(MicroSeconds(100)));
	std::cout<<"Test type is " << pfabric_test<<" PReparing for EXPRESSPASS \n";
	break;

    case 9:
	// NDP (cut-payload-on-overflow, receiver-paced via PULL)
        sltype = 1;
	cltype = 1;
	dltype = 1;
	fltype = 1;
	bltype = 1;
	is_ndp = true;
	qdiscTypeId = "ns3::NdpQueueDisc";
	tcpTypeId = "ns3::TcpNewReno"; // Unused: flows run over NdpL4Protocol
	// BDP-sized data band (matches Homa's RttPackets for buffer parity).
	// MEASURED (seed 4, 5 bursts, load 0.8/0.9): the paper's 8-packet
	// band is WORSE here -- normalized FCT 2.08 vs 1.71 at 0.9, with
	// 10-100KB flows hit hardest (2.43 vs 1.70) -- because at 50Gbps the
	// queueing delay a deep buffer adds (~10us/hop) is cheaper than the
	// pull round-trips needed to recover the extra trims a shallow buffer
	// causes. The paper's 8 was sized for 10Gbps + 9KB MTU, where the
	// per-packet queueing cost is ~45x larger relative to the RTT.
	Config::SetDefault("ns3::NdpQueueDisc::DataMaxPackets", UintegerValue(42));
	Config::SetDefault("ns3::NdpQueueDisc::ControlMaxPackets", UintegerValue(1125));
	Config::SetDefault("ns3::NdpQueueDisc::WrrRatio", UintegerValue(10));
	// link_capacity is in Mbps (matches XPass's MaxCreditRate calc above);
	// this is the host access-link rate NDP paces PULLs against.
	Config::SetDefault("ns3::NdpL4Protocol::ReceiverLinkRate",
	                   DataRateValue(DataRate(static_cast<uint64_t>(link_capacity * 1e6))));
	// EXPERIMENT: 1ms was justified against the paper's own ~400us
	// worst-case queueing assumption; this topology's actual worst case
	// (DataMaxPackets=42 @ 50Gbps) is under 10us, so 1ms is ~100x looser
	// than needed here -- a single spurious RTO would dominate a flow's
	// FCT in a network this fast. Matching Homa's tighter InbndRtxTimeout.
	Config::SetDefault("ns3::NdpL4Protocol::RetransmitTimeout", TimeValue(MicroSeconds(100)));
	// EXPERIMENT: the 150000B default is sized for the paper's own 135KB
	// incast worked example, not this topology. Paper Sec 3.2 describes
	// this as "a full window of data in the first RTT" -- i.e. BDP-scaled,
	// same idea as Homa's RttPackets above (~10us RTT @ 50Gbps = 62.5KB).
	Config::SetDefault("ns3::NdpL4Protocol::InitialWindowBytes", UintegerValue(62500));
	// Paper Sec 3.1 offers pull-queue servicing as either plain fair
	// (round-robin) or "strict prioritization when a flow has higher
	// priority" -- the latter is what gives NDP its claimed straggler/
	// short-flow prioritization under contention. Enable SRPT-by-remaining-
	// bytes here so the high-load comparison reflects the paper's full
	// design, not just the fair-only default.
	Config::SetDefault("ns3::NdpL4Protocol::PrioritizePullQueue", BooleanValue(true));
	std::cout<<"Test type is " << pfabric_test<<" PReparing for NDP \n";
	break;

    default:
	// Market
    	tcpTypeId = "ns3::TcpMarket";
    	qdiscTypeId = "ns3::MarketQueueDisc";
	cltype = 3;
        sltype = 1;
	dltype = 2;
	fltype = 0;
	bltype = 4;
	std::cout<<"Test type is " << pfabric_test<<" PReparing for MARKET \n";
	break;

    }

    bool isSack = true;
    uint32_t delAckCount = 1;
    std::string recovery = "ns3::TcpClassicRecovery";


    //ns3::PacketMetadata::Enable ();
    //ns3::Packet::EnablePrinting ();
    LogComponentEnable("MarketSimulatorFattree", LOG_LEVEL_INFO);
    //LogComponentEnable("EdfBidPredictor", LOG_LEVEL_INFO);
    //LogComponentEnable("TcpSocketBase", LOG_LEVEL_INFO);
    //LogComponentEnable ("Ipv4GlobalRouting", LOG_LEVEL_ALL);
    //LogComponentEnable ("GlobalValue", LOG_LEVEL_ALL);

    // Set default sender and receiver buffer size as 1MB
    Config::SetDefault("ns3::TcpSocket::SndBufSize", UintegerValue(1 << 24));
    Config::SetDefault("ns3::TcpSocket::RcvBufSize", UintegerValue(1 << 24));

    // Set default initial congestion window as 10 segments
    Config::SetDefault("ns3::TcpSocket::InitialCwnd", UintegerValue(20));

    // Set default delayed ack count to a specified value
    Config::SetDefault("ns3::TcpSocket::DelAckCount", UintegerValue(delAckCount));

    // Set default segment size of TCP packet to a specified value
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(segmentSize));

    // Enable/Disable SACK in TCP
    Config::SetDefault("ns3::TcpSocketBase::Sack", BooleanValue(isSack));

    // Set default parameters for queue discipline. NdpQueueDisc has no
    // generic MaxSize attribute -- it sizes its DATA/CONTROL bands
    // separately via DataMaxPackets/ControlMaxPackets (set in case 9
    // above), so setting a default here would abort with NS_FATAL.
    if (!is_ndp)
    {
        Config::SetDefault(qdiscTypeId + "::MaxSize", QueueSizeValue(QueueSize("100p")));
    }

    // Set parameters for RTO
    Config::SetDefault ("ns3::TcpSocketBase::MinRto", TimeValue (MicroSeconds (200)));
    Config::SetDefault ("ns3::TcpSocketBase::RtoBackoff", BooleanValue (rto_backoff));
    Config::SetDefault ("ns3::TcpSocket::DataRetries", UintegerValue (100000000)); // Example: allow 20 retries
    Config::SetDefault ("ns3::TcpSocket::ConnCount", UintegerValue (100000000)); // Example: allow 20 retries
    Config::SetDefault("ns3::TcpSocketState::LinkRate", DoubleValue(link_capacity));

    TypeId qdTid;
    NS_ABORT_MSG_UNLESS(TypeId::LookupByNameFailSafe(qdiscTypeId, &qdTid), "TypeId " << qdiscTypeId << " not found");

    // Set recovery algorithm and TCP variant
    Config::SetDefault("ns3::TcpL4Protocol::RecoveryType", TypeIdValue(TypeId::LookupByName(recovery)));
    TypeId tcpTid;
    NS_ABORT_MSG_UNLESS(TypeId::LookupByNameFailSafe(tcpTypeId, &tcpTid),
                        "TypeId " << tcpTypeId << " not found");
    Config::SetDefault("ns3::TcpL4Protocol::SocketType", TypeIdValue(TypeId::LookupByName(tcpTypeId)));

    // ----------------- Leaf-Spine Fat Tree parameters Topology creation -------------------
    // ---------- parameters ----------
    uint32_t    numLeaf      = 9;
    uint32_t    numSpine     = 4;
    uint32_t    hostsPerLeaf = 16;
    std::string accessRate   = "50Gbps";
    std::string spineRate    = "";          // will auto‑fill from oversub if empty
    double      oversub      = 1;          // ≥1.0

    // ----- derive spineRate if not provided -----
    if (spineRate.empty ())
    {
        DataRate accessBw (accessRate);
        uint64_t spineBps =
            static_cast<uint64_t>((hostsPerLeaf * accessBw.GetBitRate ()) /
                                   (numSpine * oversub));
        std::ostringstream ss;
        ss << spineBps << "bps";
        spineRate = ss.str ();
    }

    // ---------- node creation ----------
    NodeContainer spineNodes;
    spineNodes.Create(numSpine);

    NodeContainer leafNodes;
    leafNodes.Create(numLeaf);
    std::vector<NodeContainer> hostNodes(numLeaf);

    for (uint32_t i = 0; i < numLeaf; ++i)
      {
          hostNodes[i].Create(hostsPerLeaf);
      }

    // ----- internet sack -----

    InternetStackHelper internet;
    internet.Install(spineNodes);
    internet.Install(leafNodes);

    for (uint32_t l = 0; l < numLeaf; ++l)
    {
          internet.Install(hostNodes[l]);
    }

    // ----- link helpers -----
    PointToPointHelper p2pHost;
    p2pHost.SetDeviceAttribute ("DataRate", StringValue (accessRate));
    p2pHost.SetChannelAttribute ("Delay", TimeValue (MicroSeconds (1)));

    PointToPointHelper p2pUplink;
    p2pUplink.SetDeviceAttribute ("DataRate", StringValue (spineRate));
    p2pUplink.SetChannelAttribute ("Delay", TimeValue (MicroSeconds (1)));

    std::vector<NetDeviceContainer> allDevices;
    NetDeviceContainer allDevsFlat;

    // Host ↔ Leaf links
    for (uint32_t l = 0; l < numLeaf; ++l)
      {
        for (uint32_t h = 0; h < hostsPerLeaf; ++h)
          {
            NetDeviceContainer dev = p2pHost.Install(leafNodes.Get(l), hostNodes[l].Get(h));
            allDevices.push_back(dev);
    	    // Portgas D. Ace
    	    // I am gonna create an EDF bid predictor on all the nodes now
    	    Ptr<BidRegistrar> bid_log_tool = CreateObject<BidRegistrar> ();
    	    (hostNodes[l].Get(h))->AggregateObject(bid_log_tool);
          }
      }
    // Leaf ↔ Spine full‑mesh uplinks (1 link per spine)
    for (uint32_t l = 0; l < numLeaf; ++l)
      {
        for (uint32_t s = 0; s < numSpine; ++s)
          {
            NetDeviceContainer dev = p2pUplink.Install(leafNodes.Get(l), spineNodes.Get(s));
            allDevices.push_back(dev);
          }
      }

    for (const auto& dc : allDevices) 
    {
    	for (uint32_t k = 0; k < dc.GetN(); ++k)
		allDevsFlat.Add(dc.Get(k));
    }	


    // ----- Install QueueDisc -----
    TrafficControlHelper tch;
    tch.SetRootQueueDisc(qdiscTypeId);
    QueueDiscContainer qds = tch.Install(allDevsFlat);
    for (uint32_t i = 0; i < 2*allDevices.size(); ++i)
    {
	Ptr<QueueDisc> qd = qds.Get(i);
	std::cout<<"Queue : " << i << " \n"; 
	// leaf↔spine links sit after the host links
	Ptr<MarketQueueDisc> mqd = DynamicCast<MarketQueueDisc>(qd);
	Ptr<MarketQueueDiscWithPriority> mpqd = DynamicCast<MarketQueueDiscWithPriority>(qd);
	Ptr<RedQueueDisc> rqd = DynamicCast<RedQueueDisc>(qd);
	if(mqd) {
		mqd->SetAttribute("ID", UintegerValue(i));
		mqd->SetAttribute("Mode", UintegerValue(mmode));
    		if (i >= 2 * numLeaf * hostsPerLeaf)
		{
		   mqd->SetAttribute("OverCom", UintegerValue(hostsPerLeaf/(numSpine * oversub)));
		}
	}
	if(mpqd) {
		mpqd->SetAttribute("ID", UintegerValue(i));
		mpqd->SetAttribute("Mode", UintegerValue(mmode));
    		if (i >= 2 * numLeaf * hostsPerLeaf)
		{
		   mpqd->SetAttribute("OverCom", UintegerValue(hostsPerLeaf/(numSpine * oversub)));
		}
	}
	if(rqd) {
    		if (i >= 2 * numLeaf * hostsPerLeaf)
		{
		   rqd->SetAttribute("MinTh", DoubleValue(ecn_thresh*oversub));
		   rqd->SetAttribute("MaxTh", DoubleValue(ecn_thresh*oversub));
		}
		else {
		   rqd->SetAttribute("MinTh", DoubleValue(ecn_thresh));
		   rqd->SetAttribute("MaxTh", DoubleValue(ecn_thresh));
		}
	}
	// ExpressPass: each port's credit token bucket refills at the port's
	// line rate scaled by the credit-to-data wire-size ratio (84/1586).
	Ptr<XPassQueueDisc> xqd = DynamicCast<XPassQueueDisc>(qd);
	if(xqd) {
		DataRate portRate((i >= 2 * numLeaf * hostsPerLeaf) ? spineRate : accessRate);
		uint64_t creditBps = static_cast<uint64_t>(portRate.GetBitRate() * 84.0 / (84.0 + 1502.0));
		xqd->SetAttribute("CreditTokenRate", DataRateValue(DataRate(creditBps)));
	}
    }

    // ----- IP addressing -----
    Ipv4AddressHelper ipv4;
    uint32_t subnet = 0;
    for (auto const& dc : allDevices)
      {
        std::ostringstream sb;
        sb << "10." << ((subnet >> 8) & 0xff) << "." << (subnet & 0xff) << ".0";
        ipv4.SetBase(Ipv4Address (sb.str ().c_str ()), "255.255.255.0");
        ipv4.Assign(dc);
        ++subnet;
      }
    
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    // Install the Homa/ExpressPass/NDP transport on all end hosts (senders
    // and receivers). Must happen after the links exist so the protocol can
    // discover the link rate / MTU.
    if (is_homa || is_xpass || is_ndp)
    {
        for (uint32_t l = 0; l < numLeaf; ++l)
        {
            for (uint32_t h = 0; h < hostsPerLeaf; ++h)
            {
                if (is_homa)
                {
                    Ptr<HomaL4Protocol> homa = CreateObject<HomaL4Protocol>();
                    hostNodes[l].Get(h)->AggregateObject(homa);
                }
                else if (is_xpass)
                {
                    Ptr<XPassL4Protocol> xpass = CreateObject<XPassL4Protocol>();
                    hostNodes[l].Get(h)->AggregateObject(xpass);
                }
                else
                {
                    Ptr<NdpL4Protocol> ndp = CreateObject<NdpL4Protocol>();
                    hostNodes[l].Get(h)->AggregateObject(ndp);
                }
            }
        }
    }

    // ----------------- Log directories and files creation -------------------
    // Create directories to store dat files
    struct stat buffer;
    int retVal [[maybe_unused]];
    if ((stat(dir.c_str(), &buffer)) == 0)
    {
        std::string dirToRemove = "rm -rf " + dir;
        retVal = system(dirToRemove.c_str());
        NS_ASSERT_MSG(retVal == 0, "Error in return value");
    }

    SystemPath::MakeDirectories(dir);
    SystemPath::MakeDirectories(dir + "/pcap/");
    SystemPath::MakeDirectories(dir + "/queueTraces/");
    SystemPath::MakeDirectories(dir + "/cwndTraces/");
    SystemPath::MakeDirectories(dir + "/AITraces/");
    SystemPath::MakeDirectories(dir + "/TputTraces/");

    std::cout<<"Done with topology, generating traffic now \n";

    streampd0 = asciiTraceHelper.CreateFileStream(dir + "/queueTraces/auctionstatus0.txt");
    streamnew = asciiTraceHelper.CreateFileStream(dir + "/cwndTraces/cwnd-" + std::to_string(0) + ".dat");   	    
    streamai = asciiTraceHelper.CreateFileStream(dir + "/AITraces/target-" + std::to_string(0) + ".dat");
    streambid = asciiTraceHelper.CreateFileStream(dir + "/AITraces/maxbid-" + std::to_string(0) + ".dat");
    streamcftrace = asciiTraceHelper.CreateFileStream(dir + "/AITraces/cflow_trace.txt");
    streamfstrace = asciiTraceHelper.CreateFileStream(dir + "/AITraces/flowsize_trace.txt");
    streamtype = asciiTraceHelper.CreateFileStream(dir + "/AITraces/flowtype_trace.txt");
    streampayments = asciiTraceHelper.CreateFileStream(dir + "/AITraces/probe_payments.txt");

    ThroughputStream = asciiTraceHelper.CreateFileStream(dir + "/TputTraces/allnodestput.dat");


    Ptr<NetDevice> dev = leafNodes.Get(0)->GetDevice(2);
    Ptr<TrafficControlLayer> tc  = leafNodes.Get(0)->GetObject<TrafficControlLayer> ();
    QueueDiscContainer qd = tc->GetRootQueueDiscOnDevice(dev);
    Ptr<ns3::MarketQueueDisc> marketqd0 = DynamicCast<ns3::MarketQueueDisc> (qd.Get(0));
    Ptr<ns3::MarketQueueDiscWithPriority> marketpqd0 = DynamicCast<ns3::MarketQueueDiscWithPriority> (qd.Get(0));

    if (marketqd0)
    	marketqd0->TraceConnectWithoutContext ("AuctionStatus", MakeBoundCallback(&AuctionStatusTrace, streampd0));
    else if (marketpqd0)
    	marketpqd0->TraceConnectWithoutContext ("AuctionStatus", MakeBoundCallback(&AuctionStatusTrace, streampd0));

    if (enable_traces == 1)
    {
        Simulator::Schedule(Seconds(1) + throughputInterval, &TraceThroughput, ThroughputStream, throughputInterval);
    }



    // ---------------------- Create traffic - Generate short websearch Flows ---------------------
    // FlowSizes
    flowSizeRv_ws->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_dm->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_lg->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_cl->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_bl->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_fr->SetAttribute("Interpolate", BooleanValue(true));
    flowSizeRv_dl->SetAttribute("Interpolate", BooleanValue(true));

    // Load the CDF from a file
    // ---------------------- Create traffic - Generate websearch Flows ---------------------
    std::string flowSizeCdfFile_ws = "CDF/websearch_cdf.txt";	// Change to websearch cdf for short flows
    double flowsize_factor_ws = LoadCdfFromFile(flowSizeCdfFile_ws, flowSizeRv_ws);

    double min_fs_loc = min_fs;
    double max_fs_loc = max_fs;

    // ---------------------- Create traffic - Generate data mining Flows ---------------------
    std::string flowSizeCdfFile_dm = "CDF/datamining_cdf.txt";
    double flowsize_factor_dm = LoadCdfFromFile(flowSizeCdfFile_dm, flowSizeRv_dm);

    // ---------------------- Create traffic - Generate deadline Flows ---------------------
    std::string flowSizeCdfFile_lg = "CDF/long_cdf.txt";
    double flowsize_factor_lg = LoadCdfFromFile(flowSizeCdfFile_lg, flowSizeRv_lg);


    // ---------------------- Create traffic - Generate Coflows ---------------------
    std::string flowSizeCdfFile_cl = "CDF/coflow_cdf.txt";
    double flowsize_factor_cl = LoadCdfFromFile(flowSizeCdfFile_cl, flowSizeRv_cl);

    // ---------------------- Create traffic - Generate BestEffort storage ---------------------
    std::string flowSizeCdfFile_bl = "CDF/uniform_cdf.txt";
    double flowsize_factor_bl = LoadCdfFromFile(flowSizeCdfFile_bl, flowSizeRv_bl);

    // ---------------------- Create traffic - Generate fair ---------------------
    std::string flowSizeCdfFile_fr = "CDF/fair_cdf.txt";
    double flowsize_factor_fr = LoadCdfFromFile(flowSizeCdfFile_fr, flowSizeRv_fr);

    // ---------------------- Create traffic - Generate long ---------------------
    std::string flowSizeCdfFile_dl = "CDF/deadline_cdf.txt";
    double flowsize_factor_dl = LoadCdfFromFile(flowSizeCdfFile_dl, flowSizeRv_dl);


    // ---------------------- Generate Valuation curves for short flows ---------------------
    std::cout<<"Simulator has min fs : " << min_fs << " max fs : " << max_fs << "\n";
    uint32_t NN=2000;
    double min_fct_factor = static_cast<double>(1.0*min_fs*8/link_capacity); //us
    double max_fct_factor = static_cast<double>(1.05*max_fs*8/link_capacity); //us
    for (uint32_t i=0; i<NN; i++) {
	metric.push_back(static_cast<double>(min_fs + (max_fs - min_fs)*i/NN));
        value.push_back(1000 - 1000*i/NN); 
    }
    std::cout<<"Metric : " << metric[0] << " " << metric[NN/2]<<" \n"; 
    std::cout<<"value : " << value[0] << " " << value[NN/2]<<" \n"; 


    // Load the cflow ordering
    LoadCflowOrdering();

    double approx_mean_flowsize = ((flowsize_factor_ws)*short_percent + (1-short_percent)*flowsize_factor_lg)*(sl_percent) + (flowsize_factor_dl*dl_percent) + cl_percent*num_flows_per_coflow*0.5*flowsize_factor_cl + flowsize_factor_fr*fl_percent + flowsize_factor_bl*bl_percent;

    // SLO rows are extra arrivals riding the same exponential interarrival
    // clock, so with slo_test=1 the realized mean size per arrival is a blend
    // of background and SLO sizes. Fold the SLO flows into the mean so the
    // nominal load stays the actual offered byte load.
    if (slo_test == 1 && !slo_targets.empty())
    {
        double slo_mean_bytes = 0.0;
        for (const auto& spec : slo_targets)
        {
            slo_mean_bytes += static_cast<double>(SlotsToBytes(spec.size_slots));
        }
        slo_mean_bytes /= static_cast<double>(slo_targets.size());

        double bg_flows = static_cast<double>(num_clients) * num_bursts
                          + ((is_burst == 1) ? 100.0 : 0.0);
        double frac_slo = static_cast<double>(slo_targets.size())
                          / (bg_flows + static_cast<double>(slo_targets.size()));
        double blended = (1.0 - frac_slo) * approx_mean_flowsize
                         + frac_slo * slo_mean_bytes;
        std::cout << "SLO-aware load: bg mean " << approx_mean_flowsize
                  << " B, SLO mean " << slo_mean_bytes << " B, SLO frac "
                  << frac_slo << ", blended mean " << blended << " B\n";
        approx_mean_flowsize = blended;
    }
    // Inter-arrival times
    Ptr<ExponentialRandomVariable> interArrivalTimeRv = CreateObject<ExponentialRandomVariable>();
    interArrivalTimeRv->SetAttribute("Mean", DoubleValue(1e-6*approx_mean_flowsize*16.0/(load * hostsPerLeaf * numLeaf * link_capacity)));
    interArrivalTimeRv->SetAttribute("Bound", DoubleValue(0.01));

    // Inter-burst times
    Ptr<UniformRandomVariable> interBurstTimeRv = CreateObject<UniformRandomVariable>();
    interBurstTimeRv->SetAttribute("Min", DoubleValue(0.10));
    interBurstTimeRv->SetAttribute("Max", DoubleValue(0.40));

    // Burst/hotspot arrival times
    Ptr<ExponentialRandomVariable> HPTimeRv = CreateObject<ExponentialRandomVariable>();
    HPTimeRv->SetAttribute("Mean", DoubleValue(1e-6*approx_mean_flowsize*8.0/(load * hostsPerLeaf * numLeaf * link_capacity)));
    HPTimeRv->SetAttribute("Bound", DoubleValue(0.005));

    // ---------------------------- Install applications everywhere -------------------------
    // Install packet sink at receiver side
    uint16_t port = 1000;

    uint64_t flowsize = 1;
    double ts = 0;
    double cts = 0;
    double tdl = 0;
    uint16_t fid = 1;
    uint32_t src_leaf = 0, src_host = 0, dl_src_leaf = 0, dl_src_host = 0, dst_leaf = numLeaf-1, dst_host = 1;
    uint32_t even = 0;
    uint32_t odd = 0;

    // Sample the source and destination
    Ptr<UniformRandomVariable> uni = CreateObject<UniformRandomVariable> ();
    uni->SetAttribute ("Min", DoubleValue (0));
    uni->SetAttribute ("Max", DoubleValue (hostsPerLeaf*numLeaf-1));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni2 = CreateObject<UniformRandomVariable> ();
    uni2->SetAttribute ("Min", DoubleValue (0));
    uni2->SetAttribute ("Max", DoubleValue (num_clients));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni3 = CreateObject<UniformRandomVariable> ();
    uni3->SetAttribute ("Min", DoubleValue (2));
    uni3->SetAttribute ("Max", DoubleValue (num_flows_per_coflow));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni4 = CreateObject<UniformRandomVariable> ();
    uni4->SetAttribute ("Min", DoubleValue (1));
    uni4->SetAttribute ("Max", DoubleValue (4));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni5 = CreateObject<UniformRandomVariable> ();
    uni5->SetAttribute ("Min", DoubleValue (0));
    uni5->SetAttribute ("Max", DoubleValue (numLeaf-1));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni6 = CreateObject<UniformRandomVariable> ();
    uni6->SetAttribute ("Min", DoubleValue (0));
    uni6->SetAttribute ("Max", DoubleValue (hostsPerLeaf-1));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> unin = CreateObject<UniformRandomVariable> ();
    unin->SetAttribute ("Min", DoubleValue (0));
    unin->SetAttribute ("Max", DoubleValue (1));   // +1 because upper bound is exclusive

    Ptr<UniformRandomVariable> uni7 = CreateObject<UniformRandomVariable> ();

    Ptr<ExponentialRandomVariable> unid = CreateObject<ExponentialRandomVariable> ();
    Ptr<UniformRandomVariable> unidd = CreateObject<UniformRandomVariable> ();

    dl_src_node = hostNodes[dl_src_leaf].Get(dl_src_host);
    dl_dst_node = hostNodes[dst_leaf].Get(dst_host);


    // Set streams for deterministic runs
    uni->SetStream(1000);
    uni2->SetStream(1001);
    uni3->SetStream(1002);
    uni4->SetStream(1003);
    uni5->SetStream(1004);
    uni6->SetStream(1005);
    uni7->SetStream(1006);
    unin->SetStream(1007);

    flowSizeRv_ws->SetStream(1100);
    flowSizeRv_dm->SetStream(1101);
    flowSizeRv_lg->SetStream(1102);
    flowSizeRv_cl->SetStream(1103); 
    flowSizeRv_fr->SetStream(1104);
    flowSizeRv_dl->SetStream(1105);
    flowSizeRv_bl->SetStream(1106);

    unid->SetStream(1300);
    unidd->SetStream(1301);

    interArrivalTimeRv->SetStream(1401);
    interBurstTimeRv->SetStream(1402);
    HPTimeRv->SetStream(1403);

    uint32_t num_tts = num_clients * num_bursts;
    if (is_burst == 1)
	num_tts += 100;
    if (slo_test == 1)
	num_tts += slo_targets.size();

    *streamcftrace->GetStream() << numLeaf*hostsPerLeaf << " " << num_tts << "\n";
    // Start generating flows one by one
    //InstallAndScheduleNextFlow(1);

    // SLO rows are extra flows, each used once. They are split as evenly
    // as possible across bursts, then shuffled into that burst's background
    // arrivals so they ride the same exponential interarrival clock.
    std::vector<std::vector<int>> slo_plan_per_burst(num_bursts);
    if (slo_test == 1 && !slo_targets.empty() && num_bursts > 0)
    {
        Ptr<UniformRandomVariable> shuf = CreateObject<UniformRandomVariable>();
        shuf->SetAttribute("Min", DoubleValue(0.0));
        shuf->SetAttribute("Max", DoubleValue(1.0));
        shuf->SetStream(1600);
        auto shuffle_ints = [&](std::vector<int>& v) {
            for (uint32_t k = v.size(); k > 1; --k)
            {
                uint32_t j = static_cast<uint32_t>(shuf->GetValue() * k);
                if (j >= k)
                {
                    j = k - 1;
                }
                std::swap(v[k - 1], v[j]);
            }
        };

        std::vector<int> slo_ids;
        slo_ids.reserve(slo_targets.size());
        for (uint32_t k = 0; k < slo_targets.size(); ++k)
        {
            slo_ids.push_back(static_cast<int>(k));
        }
        shuffle_ints(slo_ids);

        uint32_t base = slo_ids.size() / num_bursts;
        uint32_t extra = slo_ids.size() % num_bursts;
        uint32_t cursor = 0;
        for (uint32_t b = 0; b < num_bursts; ++b)
        {
            uint32_t n_slo = base + (b < extra ? 1 : 0);
            slo_plan_per_burst[b].assign(num_clients, -1);
            for (uint32_t k = 0; k < n_slo; ++k)
            {
                slo_plan_per_burst[b].push_back(slo_ids[cursor++]);
            }
            shuffle_ints(slo_plan_per_burst[b]);
        }
        std::cout << "SLO test: " << slo_targets.size()
                  << " SLO flows split across " << num_bursts
                  << " bursts (" << base << (extra ? " or " + std::to_string(base + 1) : "")
                  << " extras each) with " << num_clients
                  << " background flows per burst\n";
    }

    std::vector<uint16_t> cflow_aid;
    for (uint32_t iu = 0; iu < num_bursts; iu++) {
    uint32_t flows_this_burst = num_clients;
    if (slo_test == 1 && iu < slo_plan_per_burst.size() && !slo_plan_per_burst[iu].empty())
    {
        flows_this_burst = slo_plan_per_burst[iu].size();
    }
    for (uint32_t i = 0; i<flows_this_burst; i++) {

	//cts = std::round(ts * 1000.0) / 1000.0;
	cts = ts;

	std::vector<uint32_t> vsrc;
	std::vector<uint32_t> vdst;
	std::vector<double> vfs;

	uint32_t reg_id = 0;
	uint32_t acf = 1;

	uint32_t who_now = 0;
	uint32_t toss = 0;
	uint16_t this_sloid = 0;
	const SloTarget* slo_spec = nullptr;

	if (slo_test == 1 && iu < slo_plan_per_burst.size() && i < slo_plan_per_burst[iu].size() &&
	    slo_plan_per_burst[iu][i] >= 0)
	{
		slo_spec = &slo_targets[slo_plan_per_burst[iu][i]];
		this_sloid = static_cast<uint16_t>(slo_spec->slo_id);
		if (slo_spec->slo_type == 1)
		{
			who_now = 1;
		}
		else if (slo_spec->slo_type == 2)
		{
			who_now = 2;
		}
		else
		{
			who_now = 0; // type 3 min-bw -> fairness class, not coflow
		}
	}
	else
	{
	// Akagami Shanks : This toss decides the kind of flow ------------------------------------------------------
	toss = uni2->GetInteger();
	if (toss < static_cast<uint32_t>(fl_percent*num_clients))
	{
		who_now = 0;
	}
	else if (toss <= static_cast<uint32_t>((sl_percent + fl_percent)*num_clients))
	{

		// TODO : do something about short percent
		who_now = 1;

	}
	else if (toss <= static_cast<uint32_t>((dl_percent + sl_percent + fl_percent)*num_clients))
	{
		who_now = 2;
	}
	else if (toss <= static_cast<uint32_t>((cl_percent + sl_percent + fl_percent + dl_percent)*num_clients))
	{
		who_now = 3;
	}
	else
	{
		who_now = 4;
	}
	}

	if (who_now != 3) {
		acf = 1;
		uint32_t x1,x2,x3, hops;
		x1 = uni->GetInteger(); 
		x2 = uni->GetInteger();
		//x2 = 133; 
		while(x1 == x2) {
			x1 = uni->GetInteger(); 
		} 



		//x1 = 0;
		//x2 = 123;
		src_leaf = x1/hostsPerLeaf;
		src_host = x1 % hostsPerLeaf;
		dst_leaf = x2/hostsPerLeaf;
		dst_host = x2 % hostsPerLeaf;


		if (src_leaf == dst_leaf) 
			hops = 2;
		else
			hops = 4;

        	std::cout<<"Source : "<<src_leaf<<" " <<src_host<< " " << (hostNodes[src_leaf].Get(src_host))->GetId() << " Dst : " << dst_leaf <<" " << dst_host<< " " << (hostNodes[dst_leaf].Get(dst_host))->GetId()<<"\n";
		
		double min_dl = 0;
		double tot_bytes = 0;
		double crit = 100;
		uint8_t fntype = 1;
		double fsd = 0;

		uint16_t ftype = 0;

		if (slo_test == 1 && slo_spec != nullptr)
		{
			fsd = static_cast<double>(SlotsToBytes(slo_spec->size_slots));
			if (slo_spec->slo_type == 1)
			{
				min_dl = 0;
				crit = 0;
				fntype = 1;
				ftype = sltype;
			}
			else if (slo_spec->slo_type == 2)
			{
				// Deadline is in microseconds; a slot is 10 us.
				// Remaining time = remaining work + slack.
				min_dl = static_cast<double>(slo_spec->size_slots) * 10.0;
				crit = static_cast<double>(slo_spec->slack_slots) * 10.0;
				fntype = 2;
				ftype = dltype;
			}
			else
			{
				min_dl = 0;
				crit = 0;
				fntype = 0;
				ftype = fltype;
			}
		}
		else if (who_now == 0)
		{
			fsd = flowSizeRv_fr->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 0;
			ftype  = fltype;


		}
		else if (who_now == 1)
		{
			double prob = unin->GetValue();
			if (prob <= short_percent)		
				fsd = flowSizeRv_ws->GetValue();
			else
				fsd = flowSizeRv_lg->GetValue();
			
			min_dl = 0;
			crit = 0;
			fntype = 1;
			ftype = sltype;


		}
		else if (who_now == 2)
		{
			double prob = unin->GetValue();
			//if (prob <= short_percent)		
			//	fsd = flowSizeRv_ws->GetValue();
			//else
			//	fsd = flowSizeRv_dl->GetValue();
			fsd = flowSizeRv_dl->GetValue();
    			//unid->SetAttribute("Mean", DoubleValue(0.5*flowsize_factor_dl*8.0/(link_capacity)));
    			//unidd->SetAttribute("Min", DoubleValue(100));
    			//unidd->SetAttribute("Max", DoubleValue(400));
    			//unid->SetAttribute("Mean", DoubleValue(1.2*flowsize*8.0/(link_capacity)));
    			//unid->SetAttribute("Mean", DoubleValue(100*flowsize_factor_dl/fsd));

			tot_bytes = (fsd/segmentSize + hops)*1500;
        		min_dl = hops*2 + static_cast<double>(8.0*tot_bytes/link_capacity);;
			//if (fsd > flowsize_factor_dl)
			//	crit = 200;
			//else
			//	crit = 200;
			//crit = static_cast<uint32_t>(unidd->GetValue());
			crit = 200;
			fntype = 2;
			ftype = dltype;


		}
		else if (who_now == 4)
		{
			fsd = flowSizeRv_bl->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 4;
			ftype = bltype;

		}
		else
		{
			fsd = flowSizeRv_ws->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 1;
			ftype = sltype;

		}


    		flowsize = static_cast<uint64_t>(fsd);
		*streamfstrace->GetStream() << fsd << "\n"; 

		// Install source application
		Ipv4Address dstAddress = hostNodes[dst_leaf].Get(dst_host)->GetObject<Ipv4>()->GetAddress(1,0).GetLocal();

    		ApplicationContainer sourcetemp;
        	Ptr<BulkSendApplication> bapp;
        	Ptr<HomaSendApplication> happ;
        	Ptr<XPassSendApplication> xapp;
        	Ptr<NdpSendApplication> napp;
		if (is_homa)
		{
			happ = CreateObject<HomaSendApplication>();
			happ->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			happ->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(happ);
			sourcetemp.Add(happ);
		}
		else if (is_xpass)
		{
			xapp = CreateObject<XPassSendApplication>();
			xapp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			xapp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(xapp);
			sourcetemp.Add(xapp);
		}
		else if (is_ndp)
		{
			napp = CreateObject<NdpSendApplication>();
			napp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			napp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(napp);
			sourcetemp.Add(napp);
		}
		else
		{
    			BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));
    			source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    			source.SetAttribute("SendSize", UintegerValue(1436));
        		sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
        		bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));
			bapp->m_flowtype = ftype;
		}

   		sourcetemp.Start(Seconds(1 + cts));
    		sourcetemp.Stop(stopTime);
        	sourceApps.Add(sourcetemp);


		
		if (bapp)
		{
        		bapp->m_flowid = fid;
        		bapp->m_appid = fid;
			bapp->m_sloid = this_sloid;
			bapp->m_valuation = value;
			bapp->m_metric = metric;
			bapp->m_numhops = hops;
			bapp->m_functype = fntype;
			bapp->m_deadline = min_dl + crit;
			// per-flow budget: edit here for heterogeneous entitlements
			bapp->m_flowBudget = ClassBudget(ftype, flow_budget);

			if ((i > num_clients/8) && (i < num_clients*7/8))
				bapp->m_allow_register = 1;
			else
				bapp->m_allow_register = 0;
		}
		else if (happ)
		{
			happ->m_flowid = fid;
			happ->m_appid = fid;
			happ->m_sloid = this_sloid;
			happ->m_numhops = hops;
			happ->m_functype = fntype;
			happ->m_deadline = min_dl + crit;
		}
		else if (xapp)
		{
			xapp->m_flowid = fid;
			xapp->m_appid = fid;
			xapp->m_sloid = this_sloid;
			xapp->m_numhops = hops;
			xapp->m_functype = fntype;
			xapp->m_deadline = min_dl + crit;
		}
		else
		{
			napp->m_flowid = fid;
			napp->m_appid = fid;
			napp->m_sloid = this_sloid;
			napp->m_numhops = hops;
			napp->m_functype = fntype;
			napp->m_deadline = min_dl + crit;
		}

		// Sincronia - everything is coflows
		if (pfabric_test == 6)
		{
			auto ia = std::find(m_cfid.begin(), m_cfid.end(), fid);
			if (ia != m_cfid.end()) {
				int ind = std::distance(m_cfid.begin(), ia);
				bapp->m_app_priority = m_corder[ind];
			}
			else {
				bapp->m_app_priority = 1;
			}
		}

		*streamtype->GetStream() << fid << " " << static_cast<int>(fntype) << " "  << (min_dl + crit) <<"\n";


		// Install Sink application
		if (is_homa)
		{
			Ptr<HomaPacketSink> hsink = CreateObject<HomaPacketSink>();
			hsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			hsink->m_flowid = fid;
			hsink->m_appid = fid;
			hsink->m_sloid = this_sloid;
			hsink->m_functype = fntype;
			hsink->m_deadline = min_dl + crit;
			hsink->m_numhops = hops;
			hsink->m_flowStart = 1 + cts;
			// FCT is stamped at the SENDER when the final ACK arrives
			// (full round trip, same convention as the TCP baselines)
			happ->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(hsink);
			homaSinkApps.Add(hsink);
		}
		else if (is_xpass)
		{
			Ptr<XPassPacketSink> xsink = CreateObject<XPassPacketSink>();
			xsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			xsink->m_flowid = fid;
			xsink->m_appid = fid;
			xsink->m_sloid = this_sloid;
			xsink->m_functype = fntype;
			xsink->m_deadline = min_dl + crit;
			xsink->m_numhops = hops;
			xsink->m_flowStart = 1 + cts;
			xsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(xsink);
			homaSinkApps.Add(xsink);
		}
		else if (is_ndp)
		{
			Ptr<NdpPacketSink> nsink = CreateObject<NdpPacketSink>();
			nsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			nsink->m_flowid = fid;
			nsink->m_appid = fid;
			nsink->m_sloid = this_sloid;
			nsink->m_functype = fntype;
			nsink->m_deadline = min_dl + crit;
			nsink->m_numhops = hops;
			nsink->m_flowStart = 1 + cts;
			nsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(nsink);
			homaSinkApps.Add(nsink);
		}
		else
		{
    			PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        		ApplicationContainer sinktemp;
    			sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));

        		sinkApps.Add(sinktemp);
        		Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
			app->m_flowid = fid + num_clients*num_bursts*10 + 1;
		}

		if (fid%2 == 0)
			even++;
		else
			odd++;
 		// Connect the traces (TCP socket traces don't apply to Homa/XPass/NDP)
		if (!is_homa && !is_xpass && !is_ndp)
		{
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);
		}


		vsrc.push_back(x1);
		vdst.push_back(x2);
		vfs.push_back(fsd/1000000.0);
		reg_id = fid;

		port = port + 1;
		fid = fid + 1;

		// ---- Randomly inject a fixed-size probe flow ----
		if (unin->GetValue() < fixed_flow_prob)
		{

			testflow_count++;
			uint32_t px1 = uni->GetInteger();
			uint32_t px2 = uni->GetInteger();
			while (px1 == px2)
				px2 = uni->GetInteger();

			uint32_t p_src_leaf = px1 / hostsPerLeaf;
			uint32_t p_src_host = px1 % hostsPerLeaf;
			uint32_t p_dst_leaf = px2 / hostsPerLeaf;
			uint32_t p_dst_host = px2 % hostsPerLeaf;
			uint32_t p_hops = (p_src_leaf == p_dst_leaf) ? 2 : 4;

			std::cout << "Injecting fixed-size probe flow " << fid
			          << " (" << fixed_flow_size << " B) from "
			          << p_src_leaf << "/" << p_src_host
			          << " to " << p_dst_leaf << "/" << p_dst_host << "\n";

			tot_bytes = (fixed_flow_size/segmentSize + hops)*1500;
        		min_dl = hops*2 + static_cast<double>(8.0*tot_bytes/link_capacity);;
			crit = 200;

			Ipv4Address p_dstAddr =
			    hostNodes[p_dst_leaf].Get(p_dst_host)->GetObject<Ipv4>()->GetAddress(1, 0).GetLocal();

			if (is_homa)
			{
				Ptr<HomaSendApplication> p_happ = CreateObject<HomaSendApplication>();
				p_happ->SetAttribute("Remote", AddressValue(InetSocketAddress(p_dstAddr, port)));
				p_happ->SetAttribute("MaxBytes", UintegerValue(fixed_flow_size));
				hostNodes[p_src_leaf].Get(p_src_host)->AddApplication(p_happ);
				ApplicationContainer p_srctemp(p_happ);
				p_srctemp.Start(Seconds(1 + cts));
				p_srctemp.Stop(stopTime);
				sourceApps.Add(p_srctemp);

				p_happ->m_flowid   = fid;
				p_happ->m_appid    = fid;
				p_happ->m_numhops  = p_hops;
				p_happ->m_functype = 2;
				p_happ->m_deadline = min_dl + crit;

				*streamfstrace->GetStream() << static_cast<double>(fixed_flow_size) << "\n";
				*streamtype->GetStream()    << fid << " 1 " << (min_dl + crit) << "\n";

				Ptr<HomaPacketSink> p_hsink = CreateObject<HomaPacketSink>();
				p_hsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				p_hsink->m_flowid = fid;
				p_hsink->m_appid = fid;
				p_hsink->m_functype = 2;
				p_hsink->m_deadline = min_dl + crit;
				p_hsink->m_numhops = p_hops;
				p_hsink->m_flowStart = 1 + cts;
				// FCT is stamped at the SENDER when the final ACK arrives
				p_happ->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				// Feed the probe-flow summary (FCT / deadline-met; payments stay 0 in Homa)
				p_happ->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&HomaProbeStats, streampayments));
				hostNodes[p_dst_leaf].Get(p_dst_host)->AddApplication(p_hsink);
				homaSinkApps.Add(p_hsink);

				port++;
				fid++;
			}
			else if (is_xpass)
			{
				Ptr<XPassSendApplication> p_xapp = CreateObject<XPassSendApplication>();
				p_xapp->SetAttribute("Remote", AddressValue(InetSocketAddress(p_dstAddr, port)));
				p_xapp->SetAttribute("MaxBytes", UintegerValue(fixed_flow_size));
				hostNodes[p_src_leaf].Get(p_src_host)->AddApplication(p_xapp);
				ApplicationContainer p_srctemp(p_xapp);
				p_srctemp.Start(Seconds(1 + cts));
				p_srctemp.Stop(stopTime);
				sourceApps.Add(p_srctemp);

				p_xapp->m_flowid   = fid;
				p_xapp->m_appid    = fid;
				p_xapp->m_numhops  = p_hops;
				p_xapp->m_functype = 2;
				p_xapp->m_deadline = min_dl + crit;

				*streamfstrace->GetStream() << static_cast<double>(fixed_flow_size) << "\n";
				*streamtype->GetStream()    << fid << " 1 " << (min_dl + crit) << "\n";

				Ptr<XPassPacketSink> p_xsink = CreateObject<XPassPacketSink>();
				p_xsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				p_xsink->m_flowid = fid;
				p_xsink->m_appid = fid;
				p_xsink->m_functype = 2;
				p_xsink->m_deadline = min_dl + crit;
				p_xsink->m_numhops = p_hops;
				p_xsink->m_flowStart = 1 + cts;
				p_xsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				// Feed the probe-flow summary (FCT / deadline-met; payments stay 0 in ExpressPass)
				p_xsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&HomaProbeStats, streampayments));
				hostNodes[p_dst_leaf].Get(p_dst_host)->AddApplication(p_xsink);
				homaSinkApps.Add(p_xsink);

				port++;
				fid++;
			}
			else if (is_ndp)
			{
				Ptr<NdpSendApplication> p_napp = CreateObject<NdpSendApplication>();
				p_napp->SetAttribute("Remote", AddressValue(InetSocketAddress(p_dstAddr, port)));
				p_napp->SetAttribute("MaxBytes", UintegerValue(fixed_flow_size));
				hostNodes[p_src_leaf].Get(p_src_host)->AddApplication(p_napp);
				ApplicationContainer p_srctemp(p_napp);
				p_srctemp.Start(Seconds(1 + cts));
				p_srctemp.Stop(stopTime);
				sourceApps.Add(p_srctemp);

				p_napp->m_flowid   = fid;
				p_napp->m_appid    = fid;
				p_napp->m_numhops  = p_hops;
				p_napp->m_functype = 2;
				p_napp->m_deadline = min_dl + crit;

				*streamfstrace->GetStream() << static_cast<double>(fixed_flow_size) << "\n";
				*streamtype->GetStream()    << fid << " 1 " << (min_dl + crit) << "\n";

				Ptr<NdpPacketSink> p_nsink = CreateObject<NdpPacketSink>();
				p_nsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				p_nsink->m_flowid = fid;
				p_nsink->m_appid = fid;
				p_nsink->m_functype = 2;
				p_nsink->m_deadline = min_dl + crit;
				p_nsink->m_numhops = p_hops;
				p_nsink->m_flowStart = 1 + cts;
				p_nsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				// Feed the probe-flow summary (FCT / deadline-met; payments stay 0 in NDP)
				p_nsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&HomaProbeStats, streampayments));
				hostNodes[p_dst_leaf].Get(p_dst_host)->AddApplication(p_nsink);
				homaSinkApps.Add(p_nsink);

				port++;
				fid++;
			}
			else
			{

			BulkSendHelper p_source(socketFactory, InetSocketAddress(p_dstAddr, port));
			p_source.SetAttribute("MaxBytes", UintegerValue(fixed_flow_size));
			p_source.SetAttribute("SendSize", UintegerValue(1436));

			ApplicationContainer p_srctemp = p_source.Install(hostNodes[p_src_leaf].Get(p_src_host));
			p_srctemp.Start(Seconds(1 + cts));
			p_srctemp.Stop(stopTime);
			sourceApps.Add(p_srctemp);

			Ptr<BulkSendApplication> p_bapp = DynamicCast<BulkSendApplication>(p_srctemp.Get(0));
			p_bapp->m_flowid   = fid;
			p_bapp->m_appid    = fid;
			p_bapp->m_valuation = value;
			p_bapp->m_metric   = metric;
			p_bapp->m_numhops  = p_hops;
			p_bapp->m_functype = 2;
			p_bapp->m_flowtype = dltype;
			p_bapp->m_deadline = min_dl + crit;
			p_bapp->m_flowBudget = ClassBudget(dltype, flow_budget);

			if ((i > num_clients/8) && (i < num_clients*7/8))
				p_bapp->m_allow_register = 1;
			else
				p_bapp->m_allow_register = 0;

			*streamfstrace->GetStream() << static_cast<double>(fixed_flow_size) << "\n";
			*streamtype->GetStream()    << p_bapp->m_appid << " 1 " << p_bapp->m_deadline << "\n";

			PacketSinkHelper p_sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));
			ApplicationContainer p_sinktemp = p_sink.Install(hostNodes[p_dst_leaf].Get(p_dst_host));
			sinkApps.Add(p_sinktemp);
			Ptr<PacketSink> p_app = DynamicCast<PacketSink>(p_sinktemp.Get(0));
			p_app->m_flowid = fid + num_clients * num_bursts * 10 + 1;

			double rt = static_cast<double>(fixed_flow_size*8.0/link_capacity);
			uint32_t fsn = static_cast<uint32_t>(std::max<double>(1, rt/10));

			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd,        p_bapp, fixed_flow_size, fid, streamnew);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate,  p_bapp, fid, streamai);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, p_bapp, fid);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePayments,    p_bapp, fid, fsn, streampayments);

			port++;
			fid++;
			} // end if !is_homa
		}
		// ---- End probe flow ----

	} // If of cflow_gen

	else {
		// Generate Coflows --------------------------------------------------------------------------------------------
		acf = uni3->GetInteger();

		Ptr<CoflowBidPredictor> cflow_tool = CreateObject<CoflowBidPredictor> ();
		Ptr<EdfBidPredictor> cflowedf_tool = CreateObject<EdfBidPredictor> ();
		Ptr<SrptBidPredictor> cflowsrpt_tool = CreateObject<SrptBidPredictor> ();

		
		cflowedf_tool->PopulateTables("src/internet/model/dl_bid_strategy_0.csv");
		cflowsrpt_tool->PopulateTables("src/internet/model/srpt_bid_strategy_1.csv");

		cflow_tool->m_cflowedf_bidder = cflowedf_tool;
		cflow_tool->m_cflowsrpt_bidder = cflowsrpt_tool;
		
		uint32_t appidd = num_coflows + 10000;
		cflow_aid.push_back(appidd);


                uni7->SetAttribute ("Min", DoubleValue (1));
                uni7->SetAttribute ("Max", DoubleValue (std::max<double>(1, acf/3)));   // +1 because upper bound is exclusive

                uint32_t nsrc = uni7->GetInteger();
                uint32_t ndst = std::max<uint32_t>(1, acf/nsrc);

                acf = nsrc*ndst;

                std::vector<uint32_t> isrc_lst;
                std::vector<uint32_t> idst_lst;

                std::cout<<"Number source : " << nsrc << " Number destinations : " << ndst << "\n";

                uint32_t loc = 0;
                for (uint32_t p = 0; p < nsrc; p++)
                {
                        loc = uni->GetInteger();
                        isrc_lst.push_back(loc);
                        std::cout<<"src : " << loc << " ";
                } 
                std::cout<<"\n";


                for (uint32_t p = 0; p < ndst; p++)
                {
                        loc = uni->GetInteger();
                        idst_lst.push_back(loc);
                        std::cout<<"dst : " << loc << " ";
                } 
                std::cout<<"\n";



		for (uint32_t oi = 0; oi < acf; oi++) {
			// 0 1 2 3 4 5 
			// 2 3
			// 0 0 0 1 1 1
			// 0 1 2 0 1 2	
			uint32_t x1,x2,hops;
		 	uint32_t ii = oi / ndst;
		 	uint32_t jj = oi % ndst;
			
			if (conc_cflows)
			{
				x1 = isrc_lst[ii];
				x2 = idst_lst[jj];
				while(x1 == x2) { 
					x2 = uni->GetInteger(); 
					idst_lst[jj] = x2;
				} 
			}
			else
			{
				x1 = uni->GetInteger();	
				x2 = uni->GetInteger();	
				while(x1 == x2) {
					x1 = uni->GetInteger(); 
				} 
			}
			src_leaf = x1/hostsPerLeaf;
			src_host = x1 % hostsPerLeaf;
			dst_leaf = x2/hostsPerLeaf;
			dst_host = x2 % hostsPerLeaf;

			dl_index.push_back(x1);



			if (src_leaf == dst_leaf) 
				hops = 2;
			else
				hops = 4;


        		std::cout<< ii << " " << jj << " Coflow Source : "<<src_leaf<<" " <<src_host<< " " << (hostNodes[src_leaf].Get(src_host))->GetId() << " Dst : " << dst_leaf <<" " << dst_host<< " " << (hostNodes[dst_leaf].Get(dst_host))->GetId()<<"\n";

			//cts = std::round(ts * 1000.0) / 1000.0;
			cts = ts;

			double fsd = flowSizeRv_cl->GetValue();
			*streamfstrace->GetStream() << fsd << "\n";
			flowsize = static_cast<uint64_t>(fsd);
			// Install source application
			Ipv4Address dstAddress = hostNodes[dst_leaf].Get(dst_host)->GetObject<Ipv4>()->GetAddress(1,0).GetLocal();

    			ApplicationContainer sourcetemp;
        		Ptr<BulkSendApplication> bapp;
        		Ptr<HomaSendApplication> happ;
        		Ptr<XPassSendApplication> xapp;
        		Ptr<NdpSendApplication> napp;
			if (is_homa)
			{
				happ = CreateObject<HomaSendApplication>();
				happ->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
				happ->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
				hostNodes[src_leaf].Get(src_host)->AddApplication(happ);
				sourcetemp.Add(happ);
			}
			else if (is_xpass)
			{
				xapp = CreateObject<XPassSendApplication>();
				xapp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
				xapp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
				hostNodes[src_leaf].Get(src_host)->AddApplication(xapp);
				sourcetemp.Add(xapp);
			}
			else if (is_ndp)
			{
				napp = CreateObject<NdpSendApplication>();
				napp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
				napp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
				hostNodes[src_leaf].Get(src_host)->AddApplication(napp);
				sourcetemp.Add(napp);
			}
			else
			{
    				BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));
    				source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    				source.SetAttribute("SendSize", UintegerValue(1436));
        			sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
        			bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));
			}
   			sourcetemp.Start(Seconds(1 + cts));
    			sourcetemp.Stop(stopTime);
        		sourceApps.Add(sourcetemp);

			if (bapp)
			{
        			bapp->m_flowid = fid;
				bapp->m_valuation = value;
				bapp->m_metric = metric;
				bapp->m_numhops = hops;
				bapp->m_flowtype = cltype;
				bapp->m_functype = 3;
				bapp->m_deadline = 0;
				bapp->m_xsrc = x1;
				bapp->m_xdst = x2;
				bapp->m_coflow_bidder = cflow_tool;
				bapp->m_appid = appidd;
				bapp->m_flowBudget = ClassBudget(cltype, flow_budget);

				if ((i > num_clients/8) && (i < num_clients*7/8))
					bapp->m_allow_register = 1;
				else
					bapp->m_allow_register = 0;
			}
			else if (happ)
			{
				happ->m_flowid = fid;
				happ->m_appid = appidd;
				happ->m_numhops = hops;
				happ->m_functype = 3;
				happ->m_deadline = 0;
			}
			else if (xapp)
			{
				xapp->m_flowid = fid;
				xapp->m_appid = appidd;
				xapp->m_numhops = hops;
				xapp->m_functype = 3;
				xapp->m_deadline = 0;
			}
			else
			{
				napp->m_flowid = fid;
				napp->m_appid = appidd;
				napp->m_numhops = hops;
				napp->m_functype = 3;
				napp->m_deadline = 0;
			}

			// Sincronia run
			if (pfabric_test == 6)
			{
				auto ia = std::find(m_cfid.begin(), m_cfid.end(), appidd);
				if (ia != m_cfid.end()) {
					int ind = std::distance(m_cfid.begin(), ia);
					bapp->m_app_priority = m_corder[ind];
				}
				else {
					bapp->m_app_priority = 1;
				}

			}
			double rt = static_cast<double>(fsd*8.0/link_capacity);
			uint32_t fsn = static_cast<uint32_t>(std::max<double>(1, rt/10));
			cflow_tool->AddFlow(fsn, fid, x1, x2);
			*streamtype->GetStream() << appidd << " 3 " << 0 <<"\n";

			// Install Sink application
			if (is_homa)
			{
				Ptr<HomaPacketSink> hsink = CreateObject<HomaPacketSink>();
				hsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				hsink->m_flowid = fid;
				hsink->m_appid = appidd;
				hsink->m_functype = 3;
				hsink->m_deadline = 0;
				hsink->m_numhops = hops;
				hsink->m_flowStart = 1 + cts;
				// FCT is stamped at the SENDER when the final ACK arrives
				happ->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				hostNodes[dst_leaf].Get(dst_host)->AddApplication(hsink);
				homaSinkApps.Add(hsink);
			}
			else if (is_xpass)
			{
				Ptr<XPassPacketSink> xsink = CreateObject<XPassPacketSink>();
				xsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				xsink->m_flowid = fid;
				xsink->m_appid = appidd;
				xsink->m_functype = 3;
				xsink->m_deadline = 0;
				xsink->m_numhops = hops;
				xsink->m_flowStart = 1 + cts;
				xsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				hostNodes[dst_leaf].Get(dst_host)->AddApplication(xsink);
				homaSinkApps.Add(xsink);
			}
			else if (is_ndp)
			{
				Ptr<NdpPacketSink> nsink = CreateObject<NdpPacketSink>();
				nsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
				nsink->m_flowid = fid;
				nsink->m_appid = appidd;
				nsink->m_functype = 3;
				nsink->m_deadline = 0;
				nsink->m_numhops = hops;
				nsink->m_flowStart = 1 + cts;
				nsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
				hostNodes[dst_leaf].Get(dst_host)->AddApplication(nsink);
				homaSinkApps.Add(nsink);
			}
			else
			{
    				PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        			ApplicationContainer sinktemp;
    				sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));

        			sinkApps.Add(sinktemp);
        			Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
				app->m_flowid = fid + 5000;
			}

 			// Connect the traces (TCP socket traces don't apply to Homa/XPass/NDP)
			if (!is_homa && !is_xpass && !is_ndp)
			{
				Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
				Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
				Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);
			}

			vsrc.push_back(x1);
			vdst.push_back(x2);
			vfs.push_back(fsd/1000000.0);
			reg_id = num_coflows + 10000;
			port = port + 1;
			fid = fid + 1;
        		
		}


		cflow_btlnk_fs.push_back((10*cflow_tool->GetBtlnkFs())*link_capacity/8.0);
		num_coflows++;

	} // else cflow_gen

    	std::unordered_set<uint32_t> unique_src(vsrc.begin(), vsrc.end());
    	std::unordered_set<uint32_t> unique_dst(vdst.begin(), vdst.end());
		
	*streamcftrace->GetStream() << reg_id << " " << static_cast<uint32_t>(std::round(1 + cts*1000)) << " " << acf << " " << unique_src.size() << " " << unique_dst.size();
	for(uint32_t yo=0; yo < vsrc.size(); yo++) {
		*streamcftrace->GetStream() << " " << vsrc[yo] << " " << vdst[yo] << " " << vfs[yo]; 
	}
	*streamcftrace->GetStream() << "\n";

        ts = ts + interArrivalTimeRv->GetValue();
	
    }

    double itr = interBurstTimeRv->GetValue();  
    //ts = ts + itr;
    ts = ts + 1.0;
    } // Bursts for loop


    // If a hotspot or a burst is asked for
    Ptr<UniformRandomVariable> uv = CreateObject<UniformRandomVariable>();
    uv->SetAttribute("Min", DoubleValue(0.0));
    uv->SetAttribute("Max", DoubleValue(ts));

    uv->SetStream(1500);

    ts = uv->GetValue();
    uint32_t xx = uni->GetInteger();

    if (is_burst == 1)
    {
	for(uint32_t l=0; l < 100; l++)
	{

		//cts = std::round(ts * 1000.0) / 1000.0;
		cts = ts;

		std::vector<uint32_t> vsrc;
		std::vector<uint32_t> vdst;
		std::vector<double> vfs;

		uint32_t reg_id = 0;
		uint32_t acf = 1;
 		double fsd = 0;

		acf = 1;
		uint32_t x1,x2,x3, toss, hops;
        	bool generate_dl = false;
		x1 = uni->GetInteger(); 
		x2 = uni->GetInteger();
		
		if (is_hp == 0) {
			while(x1 == x2) {
				x1 = uni->GetInteger(); 
			} 
		}
		else
		{
			while(x1 == xx) {
				x1 = uni->GetInteger(); 
			} 
			x2 = xx;
		}


		src_leaf = x1/hostsPerLeaf;
		src_host = x1 % hostsPerLeaf;
		dst_leaf = x2/hostsPerLeaf;
		dst_host = x2 % hostsPerLeaf;


		if (src_leaf == dst_leaf) 
			hops = 2;
		else
			hops = 4;

        	std::cout<<"Source : "<<src_leaf<<" " <<src_host<< " " << (hostNodes[src_leaf].Get(src_host))->GetId() << " Dst : " << dst_leaf <<" " << dst_host<< " " << (hostNodes[dst_leaf].Get(dst_host))->GetId()<<"\n";
		


		toss = uni2->GetInteger();
		fsd = flowSizeRv_ws->GetValue();
    		flowsize = static_cast<uint64_t>(fsd);

		*streamfstrace->GetStream() << fsd << "\n"; 


		// Install source application
		Ipv4Address dstAddress = hostNodes[dst_leaf].Get(dst_host)->GetObject<Ipv4>()->GetAddress(1,0).GetLocal();

    		ApplicationContainer sourcetemp;
        	Ptr<BulkSendApplication> bapp;
        	Ptr<HomaSendApplication> happ;
        	Ptr<XPassSendApplication> xapp;
        	Ptr<NdpSendApplication> napp;
		if (is_homa)
		{
			happ = CreateObject<HomaSendApplication>();
			happ->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			happ->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(happ);
			sourcetemp.Add(happ);

			happ->m_flowid = fid;
			happ->m_appid = fid;
			happ->m_numhops = hops;
			happ->m_functype = 1;
			happ->m_deadline = 0;
		}
		else if (is_xpass)
		{
			xapp = CreateObject<XPassSendApplication>();
			xapp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			xapp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(xapp);
			sourcetemp.Add(xapp);

			xapp->m_flowid = fid;
			xapp->m_appid = fid;
			xapp->m_numhops = hops;
			xapp->m_functype = 1;
			xapp->m_deadline = 0;
		}
		else if (is_ndp)
		{
			napp = CreateObject<NdpSendApplication>();
			napp->SetAttribute("Remote", AddressValue(InetSocketAddress(dstAddress, port)));
			napp->SetAttribute("MaxBytes", UintegerValue(std::max<uint64_t>(1, flowsize)));
			hostNodes[src_leaf].Get(src_host)->AddApplication(napp);
			sourcetemp.Add(napp);

			napp->m_flowid = fid;
			napp->m_appid = fid;
			napp->m_numhops = hops;
			napp->m_functype = 1;
			napp->m_deadline = 0;
		}
		else
		{
    			BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));

    			source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    			source.SetAttribute("SendSize", UintegerValue(1436));

        		sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
        		bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));
        		bapp->m_flowid = fid;
        		bapp->m_appid = fid;
			bapp->m_valuation = value;
			bapp->m_metric = metric;
			bapp->m_numhops = hops;
			bapp->m_functype = 1;
			bapp->m_flowtype = sltype;
			bapp->m_deadline = 0;
			bapp->m_allow_register = 1;
			bapp->m_flowBudget = ClassBudget(sltype, flow_budget);
		}
		
   		sourcetemp.Start(Seconds(1 + cts));
    		sourcetemp.Stop(stopTime);

        	sourceApps.Add(sourcetemp);
		*streamtype->GetStream() << fid << " 1 " << 0 <<"\n";
		
		// Sincronia run
		if (pfabric_test == 6)
		{
			auto ia = std::find(m_cfid.begin(), m_cfid.end(), fid);
			if (ia != m_cfid.end()){
				int ind = std::distance(m_cfid.begin(), ia);
				bapp->m_app_priority = m_corder[ind];
			}
			else {
				bapp->m_app_priority = 1;
			}
		}



		// Install Sink application
		if (is_homa)
		{
			Ptr<HomaPacketSink> hsink = CreateObject<HomaPacketSink>();
			hsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			hsink->m_flowid = fid;
			hsink->m_appid = fid;
			hsink->m_functype = 1;
			hsink->m_deadline = 0;
			hsink->m_numhops = hops;
			hsink->m_flowStart = 1 + cts;
			// FCT is stamped at the SENDER when the final ACK arrives
			happ->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(hsink);
			homaSinkApps.Add(hsink);
		}
		else if (is_xpass)
		{
			Ptr<XPassPacketSink> xsink = CreateObject<XPassPacketSink>();
			xsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			xsink->m_flowid = fid;
			xsink->m_appid = fid;
			xsink->m_functype = 1;
			xsink->m_deadline = 0;
			xsink->m_numhops = hops;
			xsink->m_flowStart = 1 + cts;
			xsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(xsink);
			homaSinkApps.Add(xsink);
		}
		else if (is_ndp)
		{
			Ptr<NdpPacketSink> nsink = CreateObject<NdpPacketSink>();
			nsink->SetAttribute("Local", AddressValue(InetSocketAddress(Ipv4Address::GetAny(), port)));
			nsink->m_flowid = fid;
			nsink->m_appid = fid;
			nsink->m_functype = 1;
			nsink->m_deadline = 0;
			nsink->m_numhops = hops;
			nsink->m_flowStart = 1 + cts;
			nsink->TraceConnectWithoutContext("FlowStats", MakeBoundCallback(&FlowMetricTrace, streamnew));
			hostNodes[dst_leaf].Get(dst_host)->AddApplication(nsink);
			homaSinkApps.Add(nsink);
		}
		else
		{
    			PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        		ApplicationContainer sinktemp;
    			sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));

        		sinkApps.Add(sinktemp);
        		Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
			app->m_flowid = fid + num_clients*num_bursts*10 + 1;
		}

		if (fid%2 == 0)
			even++;
		else
			odd++;
 		// Connect the traces (TCP socket traces don't apply to Homa/XPass/NDP)
		if (!is_homa && !is_xpass && !is_ndp)
		{
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);
		}


		vsrc.push_back(x1);
		vdst.push_back(x2);
		vfs.push_back(fsd/1000000.0);
		reg_id = fid;

		port = port + 1;
		fid = fid + 1;

	    	std::unordered_set<uint32_t> unique_src(vsrc.begin(), vsrc.end());
	    	std::unordered_set<uint32_t> unique_dst(vdst.begin(), vdst.end());
			
		*streamcftrace->GetStream() << reg_id << " " << static_cast<uint32_t>(1 + cts*1000) << " " << acf << " " << unique_src.size() << " " << unique_dst.size();
		for(uint32_t yo=0; yo < vsrc.size(); yo++) {
			*streamcftrace->GetStream() << " " << vsrc[yo] << " " << vdst[yo] << " " << vfs[yo]; 
		}
		*streamcftrace->GetStream() << "\n";

		
	}

    }

    //InstallAndScheduleNextFlow(1);
    std::cout<< "I installed applications \n";
    NS_LOG_INFO("Even FIDs: " << even << " Odd FIDs : " << odd);
    //sourceApps[dl_index[0]].Start(Seconds(1.00001));
    //Simulator::Schedule(Simulator::Now() + Seconds(0.00001), &Application::Start, sourceApps.Get(dl_index[0]));
    //Ptr<BulkSendApplication> bapp = DynamicCast<BulkSendApplication>(sourceApps.Get(dl_index[0]));
    //Simulator::Schedule(Simulator::Now() + Seconds(0.00001), &BulkSendApplication::StartNow, bapp);



    sinkApps.Start(Seconds(1));
    sinkApps.Stop(stopTime);

    // Homa/ExpressPass sinks must be bound before the first message can
    // arrive, since neither has TCP-style connection setup / SYN
    // retransmission to recover from a receiver that isn't listening yet.
    homaSinkApps.Start(Seconds(0.5));
    homaSinkApps.Stop(stopTime);

    // Disable the internal queues of the netdevices so that my queue-disc dominates
    Config::Set ("/NodeList/*/DeviceList/*/$ns3::PointToPointNetDevice/"
             "TxQueue/MaxSize",
             QueueSizeValue (QueueSize ("1p")));


    Simulator::Stop(stopTime);
    Simulator::Run();
    std::cout.clear();   // re-enable stdout for the metric lines below
    std::cout<< "I called simulator run \n";

    if (is_ndp)
    {
        uint32_t totalTrim = 0, totalRts = 0, totalLost = 0;
        for (uint32_t qi = 0; qi < qds.GetN(); ++qi)
        {
            Ptr<NdpQueueDisc> nqd = DynamicCast<NdpQueueDisc>(qds.Get(qi));
            if (nqd)
            {
                totalTrim += nqd->GetTrimCount();
                totalRts += nqd->GetReturnToSenderCount();
                totalLost += nqd->GetTrulyLostCount();
            }
        }
        std::cout << "NDP diagnostics: trimmed=" << totalTrim
                  << " return-to-sender attempts=" << totalRts
                  << " (RTS disabled in this build, so this should be 0)"
                  << " genuinely lost=" << totalLost << "\n";
    }
    
    // After run, colelct the data from the node
    /*
    uint32_t lf = 0, ht = 0;
    for (uint32_t i = 0; i < dl_index.size(); i++)
    {
	lf = dl_index[i]/hostsPerLeaf;
	ht = dl_index[i] % hostsPerLeaf;

    	Ptr<BidRegistrar> my_bid_tool = (hostNodes[lf].Get(ht))->GetObject<BidRegistrar>();
    	my_bid_tool->GetRawBidData(streambid);
    } 
    */

    for (uint32_t l = 0; l < numLeaf; ++l)
    {
        for (uint32_t h = 0; h < hostsPerLeaf; ++h)
	{
		Ptr<BidRegistrar> my_bid_tool = (hostNodes[l].Get(h))->GetObject<BidRegistrar>();
		my_bid_tool->GetRawBidData(streambid);

	}
    }

    Simulator::Destroy();

    // Print Statistics
    uint32_t avg_num0 = 0;
    uint32_t avg_num1 = 0;
    uint32_t avg_num2 = 0;
    uint32_t avg_num3 = 0;
    uint32_t avg_num4 = 0;
    uint32_t avg_num_slo = 0;
    uint32_t slos_met = 0;
    uint32_t ncflows = 0;
    uint32_t num_noted = 0;

    uint32_t dls_met = 0;
    double pdls_met = 0;

    double avg_fct = 0;
    double tail_fct = 0;
    double avg_nfct = 0;

    double tail_min_bw = 100;
    double min_bw_95p = 100;
    std::vector<double> bw;
    double num_low_bw = 0;

    double avg_cct = 0;
    double avg_ncct = 0;

    uint16_t tdl_met = 0;

    std::vector<double> coflow_fct(num_coflows, 0);
    int dist = 0;


    for (uint32_t i=0; i < noted_aid.size(); i++)
    {
    	std::cout<<"Application : " << noted_aid[i] << " Number of flows : " << noted_fid[i].size() << "\n";
    
    	// Check whether the app is a coflow
    	auto it = std::find(cflow_aid.begin(), cflow_aid.end(), noted_aid[i]);
    
    	if (it != cflow_aid.end())
    		dist = std::distance(cflow_aid.begin(), it);
    
    	for (uint32_t j=0; j < noted_fid[i].size(); j++)
    	{
       		uint16_t sloid = (j < noted_sloid[i].size()) ? noted_sloid[i][j] : 0;
       		if (sloid != 0)
       		{
       			const SloTarget* spec = LookupSlo(sloid);
       			uint16_t slo_met = 0;
       			if (spec)
       			{
       				if (spec->slo_type == 1)
       				{
       					slo_met = (norm_FCT[i][j] <= 1.1*spec->target) ? 1 : 0;
       				}
       				else if (spec->slo_type == 2)
       				{
       					slo_met = (raw_FCT[i][j] < noted_dl[i][j]) ? 1 : 0;
       				}
       				else if (spec->slo_type == 3)
       				{
       					slo_met = (noted_bw[i][j] >= (0.9*spec->target - 0.025)) ? 1 : 0;
       				}
       			}
       			avg_num_slo++;
       			slos_met += slo_met;
       			std::cout<<"Flow : " << noted_fid[i][j] << " SLO ID : " << sloid
       			          << " Type : " << noted_type[i][j]
       			          << " FCT : " << raw_FCT[i][j] << " Normalized : " << norm_FCT[i][j]
       			          << " Deadline : " << noted_dl[i][j] << " min_bw : " << noted_bw[i][j]
       			          << " SLO met? : " << slo_met << "\n";
       			continue;
       		}

       		switch(noted_type[i][j])
       		{
       			case 0:
       			    // Fairness oriented
			    avg_num0++;
			    tail_min_bw = std::min<double>(tail_min_bw, noted_bw[i][j]);
			    bw.push_back(noted_bw[i][j]);
		            if (noted_bw[i][j] < 0.05)
				num_low_bw = num_low_bw + 1;
       			    break;
       			case 1:
       			    // SRPT oriented
       			    avg_num1++;
       			    avg_fct += raw_FCT[i][j];
       			    avg_nfct += norm_FCT[i][j];
       			    tail_fct = std::max<double>(tail_fct, raw_FCT[i][j]);
       			    break;
       			case 2:
       			    // Deadline oriented
       			    avg_num2++;
       			    if (raw_FCT[i][j] < noted_dl[i][j])
       			    {
       			    	dls_met++;
       			    	tdl_met = 1;
       			    }
       			    else
       			    {
       			    	tdl_met = 0;
       			    }
       			    break;
       			case 3:
       			    // Coflow oriented
       			    avg_num3++;
       			    coflow_fct[dist] = std::max<double>(coflow_fct[dist], raw_FCT[i][j]);
       			    break;
       			case 4:
       			    // Best Effort
       			    avg_num4++;
       			    break;
    
          }
    	
    	std::cout<<"Flow : " << noted_fid[i][j] << " Type : " << noted_type[i][j] << " FCT : " << raw_FCT[i][j] << " Normalized : " << norm_FCT[i][j] << " Deadline : " << noted_dl[i][j] << " Deadline met? : " << tdl_met << "\n";
    	}
    }
   
    num_noted = avg_num0 + avg_num1 + avg_num2 + avg_num3 + avg_num4 + avg_num_slo; 

    if (avg_num0 > 0)
    {
	std::sort(bw.begin(), bw.end());
	min_bw_95p = bw[round(avg_num0*5/100)];
	num_low_bw = num_low_bw/avg_num0;
    }
 
    if (avg_num1 > 0) 
    {
    	avg_fct = avg_fct/avg_num1;
    	avg_nfct = avg_nfct/avg_num1;
    }
    
    if (avg_num2 > 0)
    {
	pdls_met = 100.0*dls_met/avg_num2;
    }


    for (size_t io = 0 ; io < cflow_aid.size(); io++)
    {
    	double num_pkts = std::ceil(static_cast<double>(cflow_btlnk_fs[io]) / segmentSize);
    	double total_bytes = (num_pkts + 3)*1500;
    	double ideal_fct = 8 + static_cast<double>(8.0*total_bytes/link_capacity); 
    	avg_cct += coflow_fct[io];	
    	avg_ncct += coflow_fct[io]/ideal_fct;
    	std::cout<<"Coflow : " << cflow_aid[io] << " Noted CCT : " << coflow_fct[io] << " Normalized CCT : " << coflow_fct[io]/ideal_fct << "\n"; 	
    }

    if (avg_num3 > 0)
    {
    	avg_cct = avg_cct/num_coflows;
    	avg_ncct = avg_ncct/num_coflows;
    }

    if (testflow_count > 0)
    {
	testflow_payment = testflow_payment/testflow_count;
	testflow_fct = testflow_fct/testflow_count;
	testdl_met = testdl_met*100.0/testflow_count;
    }

    // flush the per-flow metric lines (stdout) before the NS_LOG summaries
    // (stderr) so the two streams don't interleave mid-line in 2>&1 logs
    std::cout.flush();

    // Completed-vs-generated accounting: FlowMetricTrace only fires for
    // flows that COMPLETE before stopTime, so any gap here means the
    // averages below are computed over a survivor-biased subset (silently
    // dropped/stalled/unfinished flows are invisible to them). Treat a
    // nonzero gap as a red flag when comparing across loads.
    NS_LOG_INFO("Generated flows : " << (fid - 1) << " Completed (noted) : " << num_finished
                << " Missing : " << ((fid - 1) - num_finished));
    NS_LOG_INFO("Noted flows : " << num_noted);
    NS_LOG_INFO("Noted SRPT flows : " << avg_num1 << " Average FCT : " << avg_fct << " Normalized : " << avg_nfct);
    NS_LOG_INFO("Noted deadline flows : " << avg_num2 << " Deadlines met : " << dls_met << " Percentage met : " << pdls_met);
    NS_LOG_INFO("Noted throughput flows : " << avg_num0 << " Tail min bw : " << tail_min_bw << " % below min bw : " << num_low_bw << " 95th percentile bw : " << min_bw_95p);
    NS_LOG_INFO("Noted SLO flows : " << avg_num_slo << " SLOs met : " << slos_met
                << " Percentage met : " << ((avg_num_slo > 0) ? (100.0 * slos_met / avg_num_slo) : 0));
    NS_LOG_INFO("Total coflows : " << num_coflows << " Average CCT : " << avg_cct << " Normalized : " << avg_ncct);
    NS_LOG_INFO("TestFlow count : " << testflow_count << " Average Payment : " << testflow_payment << " Average FCT : " << testflow_fct << " Deadlines met : " << testdl_met);

    return 0;


}
