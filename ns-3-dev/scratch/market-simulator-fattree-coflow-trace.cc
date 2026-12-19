/*
 * Copyright (c) 2019 NITK Surathkal
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Authors: Sanjoli Narang <sanjolin@mit.edu>
 *
 * Derived from market-simulator-fattree-workloaddrift.cc.
 * The only modification is in the coflow generation branch (who_now == 3):
 * flows are read from a preloaded coflow arrival trace (coflow_arrv.txt)
 * instead of being drawn from a CDF with random src/dst.
 * The coflow's arrival_ms is used to advance ts/cts so that the next
 * flow of any type is scheduled strictly in the future.
 * Everything else — topology, TCP config, who_now toss, non-coflow
 * flow generation, tracing, and statistics — is untouched.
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

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <unordered_set>

using namespace ns3;
std::string dir = "results";
Time stopTime = Seconds(4);
uint32_t num_bursts = 1;

uint32_t fltype = 0;
uint32_t sltype = 1;
uint32_t dltype = 2;
uint32_t cltype = 3;
uint32_t bltype = 4;

bool conc_cflows = true;
uint32_t segmentSize = 1436;
double link_capacity = 50000;

double avg_FCT = 0;	
double avg_raw_FCT = 0;
uint32_t num_finished = 0;
uint32_t goffset = 2;
uint32_t num_clients = 700;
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

Ptr<Node> dl_src_node;
Ptr<Node> dl_dst_node;
ApplicationContainer sourceApps;
ApplicationContainer sinkApps;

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
std::vector<std::vector<double>> norm_FCT;
std::vector<std::vector<double>> raw_FCT;
std::vector<std::vector<uint16_t>> noted_type;
std::vector<std::vector<double>> noted_dl;
std::vector<std::vector<double>> noted_bw;
std::vector<std::vector<uint16_t>> noted_fid;

NS_LOG_COMPONENT_DEFINE("MarketSimulatorFattree");

// ---------------------------------------------------------------------------
// Coflow trace structures — loaded once before the main generation loop
// ---------------------------------------------------------------------------

struct CoflowEntry
{
    uint32_t              coflow_id;
    double                arrival_ms;
    std::vector<uint32_t> srcs;      // host IDs
    std::vector<uint32_t> dsts;      // host IDs
    std::vector<double>   sizes_MB;  // per-flow size in MB
};

// Function forward declaration
std::vector<CoflowEntry> LoadCoflowTrace(const std::string& filename);

// Function forward declarations
double LoadCdfFromFile (std::string filename, Ptr<EmpiricalRandomVariable> rv);
static void CwndChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t oldCwnd, uint32_t newCwnd);
static void StateChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, TcpSocketState::TcpCongState_t oldValue, TcpSocketState::TcpCongState_t newValue);
static void RTTchange(Ptr<OutputStreamWrapper> stream, uint16_t flow, Time oldValue, Time newValue);
static void TarChange(Ptr<OutputStreamWrapper> stream, uint16_t flow, uint32_t target_rate);
static void DropAtQueue(Ptr<OutputStreamWrapper> stream, Ptr<const QueueDiscItem> item);
void TraceCwnd(Ptr<BulkSendApplication> bs_ptr, uint64_t flowsize, uint16_t flowid, Ptr<OutputStreamWrapper> stream);
void TraceTargetRate(Ptr<BulkSendApplication> bs_ptr, uint16_t flowid, Ptr<OutputStreamWrapper> stream);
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
	std::cout<<"AppID : " << app_id << " FlowMetric ID : " << flowid << " flowsize : " << flowsize << " num_pkts : " << num_pkts << "  FCT : " << fct << " RTT : " << rtt << " Ideal FCT : " << ideal_fct << " \n";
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

		noted_fid.push_back(newfid);
		raw_FCT.push_back(newfct);
		norm_FCT.push_back(newnfct);
		noted_dl.push_back(newdl);
		noted_bw.push_back(newbw);
		noted_type.push_back(newtype);
		
		num_finished++;
		
	}

}


std::vector<CoflowEntry>
LoadCoflowTrace(const std::string& filename)
{
    std::vector<CoflowEntry> coflows;
    std::ifstream file(filename.c_str());
    if (!file.is_open())
        NS_FATAL_ERROR("Could not open coflow trace file: " << filename);

    std::string line;
    while (std::getline(file, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream ss(line);
        CoflowEntry entry;
        uint32_t num_flows;
        ss >> entry.coflow_id >> entry.arrival_ms >> num_flows;
        for (uint32_t k = 0; k < num_flows; ++k)
        {
            uint32_t src, dst;
            double   size_mb;
            ss >> src >> dst >> size_mb;
            entry.srcs.push_back(src);
            entry.dsts.push_back(dst);
            entry.sizes_MB.push_back(size_mb);
        }
        if (!entry.srcs.empty())
            coflows.push_back(entry);
    }
    file.close();
    return coflows;
}

int
main(int argc, char* argv[])
{
    uint32_t stream = 1;
    // Portgas D. Ace
    double load = 2.0;
    uint32_t pfabric_test = 1;
    double ecn_thresh  = 8;
    uint32_t seed = 787;

    double sl_percent = 0;
    double dl_percent = 0;
    double cl_percent = 1;
    double fl_percent = 0;
    double bl_percent = 1 - sl_percent - dl_percent - cl_percent - fl_percent;

    double short_percent = 1;
    uint32_t is_burst = 0;
    uint32_t is_hp = 0;
    double stop = 4;
    std::string trace_file = "coflow_arrv.txt";

    std::string tcpTypeId = "ns3::TcpMarket";
    std::string qdiscTypeId = "ns3::MarketQueueDisc";

    CommandLine cmd;
    cmd.AddValue ("test_type", "Which test to run? pfabric, fair-share or Market", pfabric_test);
    uint32_t enable_traces = 0;
    cmd.AddValue ("seed", "Starting Seed", seed);
    cmd.AddValue ("outdir", "Directory for per-run traces (AITraces/, queueTraces/, ...); default results/", dir);
    cmd.AddValue ("traces", "1 = also write per-node throughput traces to results/TputTraces (large files, slow); 0 = metrics only", enable_traces);
    cmd.AddValue ("load", "Per-host offered load", load);
    cmd.AddValue ("dl", "Fraction of deadline traffic", dl_percent);
    cmd.AddValue ("cl", "Fraction of coflow traffic", cl_percent);
    cmd.AddValue ("sl", "Fraction of coflow traffic", sl_percent);
    cmd.AddValue ("sh", "Fraction of short traffic", short_percent);
    cmd.AddValue ("burst", "Add a burst", is_burst);
    cmd.AddValue ("hotspot", "Add a hotspot", is_hp);
    cmd.AddValue ("stop", "stoptime", stop);
    cmd.AddValue ("trace", "Path to coflow arrival trace file (coflow_arrv.txt)", trace_file);
    cmd.Parse (argc, argv);
  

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
    	qdiscTypeId = "ns3::MarketQueueDisc";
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

    // Set default parameters for queue discipline
    Config::SetDefault(qdiscTypeId + "::MaxSize", QueueSizeValue(QueueSize("100p")));

    // Set parameters for RTO
    Config::SetDefault ("ns3::TcpSocketBase::MinRto", TimeValue (MicroSeconds (200)));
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
	Ptr<RedQueueDisc> rqd = DynamicCast<RedQueueDisc>(qd);
	if(mqd) {
		mqd->SetAttribute("ID", UintegerValue(i));
		mqd->SetAttribute("Mode", UintegerValue(mmode));
    		if (i >= 2 * numLeaf * hostsPerLeaf)
		{
		   mqd->SetAttribute("OverCom", UintegerValue(hostsPerLeaf/(numSpine * oversub)));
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

    ThroughputStream = asciiTraceHelper.CreateFileStream(dir + "/TputTraces/allnodestput.dat");


    Ptr<NetDevice> dev = leafNodes.Get(0)->GetDevice(2);
    Ptr<TrafficControlLayer> tc  = leafNodes.Get(0)->GetObject<TrafficControlLayer> ();
    QueueDiscContainer qd = tc->GetRootQueueDiscOnDevice(dev);
    Ptr<ns3::MarketQueueDisc> marketqd0 = DynamicCast<ns3::MarketQueueDisc> (qd.Get(0));

    if (marketqd0)
    	marketqd0->TraceConnectWithoutContext ("AuctionStatus", MakeBoundCallback(&AuctionStatusTrace, streampd0));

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
    std::string flowSizeCdfFile_bl = "CDF/alibaba_cdf.txt";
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

    // Load coflow trace — used in place of CDF + random src/dst for coflows
    std::vector<CoflowEntry> cf_trace = LoadCoflowTrace(trace_file);
    uint32_t cf_idx = 0;   // rolling index into cf_trace (wraps around)
    std::cout << "Loaded " << cf_trace.size() << " coflows from " << trace_file << "\n";

    double approx_mean_flowsize = ((flowsize_factor_ws + flowsize_factor_dm)*short_percent + (1-short_percent)*flowsize_factor_lg)*(1-cl_percent) + cl_percent*20*flowsize_factor_cl;
    // Inter-arrival times
    Ptr<ExponentialRandomVariable> interArrivalTimeRv = CreateObject<ExponentialRandomVariable>();
    interArrivalTimeRv->SetAttribute("Mean", DoubleValue(1e-6*approx_mean_flowsize*16.0/(load * hostsPerLeaf * numLeaf * link_capacity)));
    interArrivalTimeRv->SetAttribute("Bound", DoubleValue(0.01));

    // Inter-burst times
    Ptr<ExponentialRandomVariable> interBurstTimeRv = CreateObject<ExponentialRandomVariable>();
    interBurstTimeRv->SetAttribute("Mean", DoubleValue(0.002));
    interBurstTimeRv->SetAttribute("Bound", DoubleValue(0.005));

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
    uni3->SetAttribute ("Max", DoubleValue (40));   // +1 because upper bound is exclusive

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

    uint32_t num_tts = num_clients;
    if (is_burst == 1)
	num_tts += 100;

    *streamcftrace->GetStream() << "144 " << num_tts << "\n";
    // Start generating flows one by one
    //InstallAndScheduleNextFlow(1);

    std::vector<uint16_t> cflow_aid;
    for (uint32_t iu = 0; iu < num_bursts; iu++) {
    for (uint32_t i = 0; i<num_clients; i++) {

	//cts = std::round(ts * 1000.0) / 1000.0;
	cts = ts;

	std::vector<uint32_t> vsrc;
	std::vector<uint32_t> vdst;
	std::vector<double> vfs;

	uint32_t reg_id = 0;
	uint32_t acf = 1;

	uint32_t who_now = 0;
	uint32_t toss = 0;

	// Akagami Shanks : This toss decides the kind of flow ------------------------------------------------------
	toss = uni2->GetInteger();
	if (toss < static_cast<uint32_t>(fl_percent*num_clients))
	{
		who_now = 0;
	}
	else if (toss < static_cast<uint32_t>((sl_percent + fl_percent)*num_clients))
	{

		// TODO : do something about short percent
		who_now = 1;

	}
	else if (toss < static_cast<uint32_t>((dl_percent + sl_percent + fl_percent)*num_clients))
	{
		who_now = 2;
	}
	else if (toss < static_cast<uint32_t>((cl_percent + sl_percent + fl_percent + dl_percent)*num_clients))
	{
		who_now = 3;
	}
	else
	{
		who_now = 4;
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



		// Install source application
		Ipv4Address dstAddress = hostNodes[dst_leaf].Get(dst_host)->GetObject<Ipv4>()->GetAddress(1,0).GetLocal();
    		BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));
    		source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    		source.SetAttribute("SendSize", UintegerValue(1436));

    		ApplicationContainer sourcetemp;
        	sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
		
   		sourcetemp.Start(Seconds(1 + cts));
    		sourcetemp.Stop(stopTime);
        	sourceApps.Add(sourcetemp);

        	Ptr<BulkSendApplication> bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));


		double prob = unin->GetValue();
		if (who_now == 0)
		{
			fsd = flowSizeRv_fr->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 0;
			bapp->m_flowtype = fltype;


		}
		else if (who_now == 1)
		{
			if (prob <= short_percent/2)		
				fsd = flowSizeRv_ws->GetValue();
			else if (prob <= short_percent)		
				fsd = flowSizeRv_dm->GetValue();
			else
				fsd = flowSizeRv_lg->GetValue();
	
			min_dl = 0;
			crit = 0;
			fntype = 1;
			bapp->m_flowtype = sltype;


		}
		else if (who_now == 2)
		{
			if (prob <= short_percent)		
				fsd = flowSizeRv_ws->GetValue();
			//if (prob <= short_percent)		
			//	fsd = flowSizeRv_dm->GetValue();
			else
				fsd = flowSizeRv_dl->GetValue();
			//fsd = flowSizeRv_dl->GetValue();
    			//unid->SetAttribute("Mean", DoubleValue(0.5*flowsize_factor_dl*8.0/(link_capacity)));
    			unidd->SetAttribute("Min", DoubleValue(100));
    			unidd->SetAttribute("Max", DoubleValue(1000));
    			//unid->SetAttribute("Mean", DoubleValue(1.2*flowsize*8.0/(link_capacity)));
    			//unid->SetAttribute("Mean", DoubleValue(100*flowsize_factor_dl/fsd));

			tot_bytes = (fsd/segmentSize + hops)*1500;
        		min_dl = hops*2 + static_cast<double>(8.0*tot_bytes/link_capacity);;
			//if (fsd > flowsize_factor_dl)
			//	crit = 200;
			//else
			//	crit = 200;
			crit = static_cast<uint32_t>(unidd->GetValue());
			fntype = 2;
			bapp->m_flowtype = dltype;


		}
		else if (who_now == 4)
		{
			fsd = flowSizeRv_bl->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 4;
			bapp->m_flowtype = bltype;

		}
		else
		{
			fsd = flowSizeRv_ws->GetValue();
			min_dl = 0;
			crit = 0;
			fntype = 1;
			bapp->m_flowtype = sltype;

		}
		

    		flowsize = static_cast<uint64_t>(fsd);
		*streamfstrace->GetStream() << fsd << "\n"; 

        	bapp->m_flowid = fid;
        	bapp->m_allow_register = 1;   // record observed prices (AITraces/maxbid-*.dat) for the market loop
        	bapp->m_appid = fid;
		bapp->m_valuation = value;
		bapp->m_metric = metric;
		bapp->m_numhops = hops;
		bapp->m_functype = fntype;
		bapp->m_deadline = min_dl + crit;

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

		*streamtype->GetStream() << bapp->m_appid << " " << static_cast<int>(fntype) << " "  << bapp->m_deadline <<"\n";


		// Install Sink application
    		PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        	ApplicationContainer sinktemp;
    		sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));
			
        	sinkApps.Add(sinktemp);
        	Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
		app->m_flowid = fid + num_clients*num_bursts*10 + 1;

		if (fid%2 == 0)
			even++;
		else
			odd++;
 		// Connect the traces
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);


		vsrc.push_back(x1);
		vdst.push_back(x2);
		vfs.push_back(fsd/1000000.0);
		reg_id = fid;

		port = port + 1;
		fid = fid + 1;

	} // If of cflow_gen

	else {
		// Generate Coflows — flows come from the preloaded trace
		// Wrap around if we exhaust the trace
		const CoflowEntry& cf = cf_trace[cf_idx % cf_trace.size()];
		cf_idx++;

		// Advance ts/cts to the coflow's trace arrival so the next
		// flow of any type is scheduled strictly in the future
		cts = cf.arrival_ms / 1000.0;
		ts  = std::max(ts, cts);

		acf = static_cast<uint32_t>(cf.srcs.size());

		Ptr<CoflowBidPredictor> cflow_tool = CreateObject<CoflowBidPredictor> ();
		Ptr<EdfBidPredictor> cflowedf_tool = CreateObject<EdfBidPredictor> ();
		Ptr<SrptBidPredictor> cflowsrpt_tool = CreateObject<SrptBidPredictor> ();

		cflowedf_tool->PopulateTables("src/internet/model/dl_bid_strategy_0.csv");
		cflowsrpt_tool->PopulateTables("src/internet/model/srpt_bid_strategy_1.csv");

		cflow_tool->m_cflowedf_bidder = cflowedf_tool;
		cflow_tool->m_cflowsrpt_bidder = cflowsrpt_tool;

		uint32_t appidd = num_coflows + 10000;
		cflow_aid.push_back(appidd);

		std::cout << "Coflow " << cf.coflow_id << " arrival=" << cts
		          << "s  flows=" << acf << "\n";

		for (uint32_t oi = 0; oi < acf; oi++) {
			uint32_t x1, x2, hops;
			x1 = cf.srcs[oi];
			x2 = cf.dsts[oi];

			src_leaf = x1/hostsPerLeaf;
			src_host = x1 % hostsPerLeaf;
			dst_leaf = x2/hostsPerLeaf;
			dst_host = x2 % hostsPerLeaf;

			dl_index.push_back(x1);

			if (src_leaf == dst_leaf)
				hops = 2;
			else
				hops = 4;

        		std::cout << oi << " Coflow Source : " << src_leaf << " " << src_host
			          << " " << (hostNodes[src_leaf].Get(src_host))->GetId()
			          << " Dst : " << dst_leaf << " " << dst_host
			          << " " << (hostNodes[dst_leaf].Get(dst_host))->GetId() << "\n";

			// cts already set to cf.arrival_ms/1000 above

			double fsd = cf.sizes_MB[oi] * 1e6;   // MB -> bytes
			*streamfstrace->GetStream() << fsd << "\n";
			flowsize = static_cast<uint64_t>(fsd);
			// Install source application
			Ipv4Address dstAddress = hostNodes[dst_leaf].Get(dst_host)->GetObject<Ipv4>()->GetAddress(1,0).GetLocal();

    			BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));

    			source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    			source.SetAttribute("SendSize", UintegerValue(1436));

    			ApplicationContainer sourcetemp;
        		sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
   			sourcetemp.Start(Seconds(1 + cts));
    			sourcetemp.Stop(stopTime);
        		sourceApps.Add(sourcetemp);

        		Ptr<BulkSendApplication> bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));
        		bapp->m_flowid = fid;
        		bapp->m_allow_register = 1;   // record observed prices (AITraces/maxbid-*.dat) for the market loop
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
			*streamtype->GetStream() << bapp->m_appid << " 3 " << bapp->m_deadline <<"\n";

			// Install Sink application
    			PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        		ApplicationContainer sinktemp;
    			sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));
				
        		sinkApps.Add(sinktemp);
        		Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
			app->m_flowid = fid + 5000;

 			// Connect the traces
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
			Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);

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
    ts = ts + itr;
    } // Bursts for loop


    // If a hotspot or a burst is asked for
    Ptr<UniformRandomVariable> uv = CreateObject<UniformRandomVariable>();
    uv->SetAttribute("Min", DoubleValue(0.0));
    uv->SetAttribute("Max", DoubleValue(ts));

    uv->SetStream(1500);

    ts = uv->GetValue();
    uint32_t xx = uni->GetInteger();
    fid++;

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

    		BulkSendHelper source(socketFactory, InetSocketAddress(dstAddress, port));

    		source.SetAttribute("MaxBytes", UintegerValue(flowsize));
    		source.SetAttribute("SendSize", UintegerValue(1436));

    		ApplicationContainer sourcetemp;

        	sourcetemp = source.Install(hostNodes[src_leaf].Get(src_host));
		
   		sourcetemp.Start(Seconds(1 + cts));
    		sourcetemp.Stop(stopTime);

        	sourceApps.Add(sourcetemp);

        	Ptr<BulkSendApplication> bapp = DynamicCast<BulkSendApplication>(sourcetemp.Get(0));
        	bapp->m_flowid = fid;
        	bapp->m_allow_register = 1;   // record observed prices (AITraces/maxbid-*.dat) for the market loop
        	bapp->m_appid = fid;
		bapp->m_valuation = value;
		bapp->m_metric = metric;
		bapp->m_numhops = hops;
		bapp->m_functype = 1;
		bapp->m_flowtype = sltype;
		bapp->m_deadline = 0;
		*streamtype->GetStream() << bapp->m_appid << " 1 " << bapp->m_deadline <<"\n";
		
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
    		PacketSinkHelper sink(socketFactory, InetSocketAddress(Ipv4Address::GetAny(), port));

        	ApplicationContainer sinktemp;
    		sinktemp = sink.Install(hostNodes[dst_leaf].Get(dst_host));
			
        	sinkApps.Add(sinktemp);
        	Ptr<PacketSink> app = DynamicCast<PacketSink>(sinktemp.Get(0));
		app->m_flowid = fid + num_clients*num_bursts*10 + 1;

		if (fid%2 == 0)
			even++;
		else
			odd++;
 		// Connect the traces
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceCwnd, bapp, flowsize, fid, streamnew);
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TraceTargetRate, bapp, fid, streamai);
		Simulator::Schedule(Seconds(1) + Seconds(cts + 0.00000001), &TracePktTransfer, bapp, fid);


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

    // Disable the internal queues of the netdevices so that my queue-disc dominates
    Config::Set ("/NodeList/*/DeviceList/*/$ns3::PointToPointNetDevice/"
             "TxQueue/MaxSize",
             QueueSizeValue (QueueSize ("1p")));


    Simulator::Stop(stopTime);
    Simulator::Run();
    std::cout<< "I called simulator run \n";
    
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
   
    num_noted = avg_num0 + avg_num1 + avg_num2 + avg_num3 + avg_num4; 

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

    NS_LOG_INFO("Noted flows : " << num_noted);
    NS_LOG_INFO("Noted SRPT flows : " << avg_num1 << " Average FCT : " << avg_fct << " Normalized : " << avg_nfct);
    NS_LOG_INFO("Noted deadline flows : " << avg_num2 << " Deadlines met : " << dls_met << " Percentage met : " << pdls_met);
    NS_LOG_INFO("Noted throughput flows : " << avg_num0 << " Tail min bw : " << tail_min_bw << " % below min bw : " << num_low_bw << " 95th percentile bw : " << min_bw_95p);
    NS_LOG_INFO("Total coflows : " << num_coflows << " Average CCT : " << avg_cct << " Normalized : " << avg_ncct);

    return 0;


}
