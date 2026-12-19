#include "dmart-helper.h"

#include "ns3/bid-registrar.h"
#include "ns3/boolean.h"
#include "ns3/config.h"
#include "ns3/double.h"
#include "ns3/log.h"
#include "ns3/nstime.h"
#include "ns3/queue-size.h"
#include "ns3/string.h"
#include "ns3/tcp-l4-protocol.h"
#include "ns3/traffic-control-helper.h"
#include "ns3/trace-helper.h"
#include "ns3/type-id.h"
#include "ns3/uinteger.h"

#include <sys/stat.h>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("DmartHelper");

DmartHelper::DmartHelper()
    : m_queueType(FIFO),
      m_hostLinkRate("50Gbps"),
      m_queueSize("100p"),
      m_rtoBackoff(true),
      m_minRto(MicroSeconds(200)),
      m_nextQueueId(0)
{
}

void
DmartHelper::SetQueueType(QueueType type)
{
    m_queueType = type;
}

void
DmartHelper::SetHostLinkRate(DataRate rate)
{
    m_hostLinkRate = rate;
}

void
DmartHelper::SetQueueSize(const std::string& size)
{
    m_queueSize = size;
}

void
DmartHelper::SetRtoBackoff(bool backoff)
{
    m_rtoBackoff = backoff;
}

void
DmartHelper::SetMinRto(Time rto)
{
    m_minRto = rto;
}

std::string
DmartHelper::GetQueueDiscTypeId() const
{
    return m_queueType == PRIO ? "ns3::MarketQueueDiscWithPriority" : "ns3::MarketQueueDisc";
}

void
DmartHelper::ConfigureDefaults() const
{
    // The sender: TcpMarket bids, probes and follows the auction outcome.
    Config::SetDefault("ns3::TcpL4Protocol::SocketType",
                       TypeIdValue(TypeId::LookupByName("ns3::TcpMarket")));
    Config::SetDefault("ns3::TcpMarket::PifoQueue", BooleanValue(m_queueType == PRIO));
    // The same TCP settings the paper's simulations use.
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1436));
    Config::SetDefault("ns3::TcpSocket::InitialCwnd", UintegerValue(20));
    Config::SetDefault("ns3::TcpSocket::DelAckCount", UintegerValue(1));
    Config::SetDefault("ns3::TcpSocketBase::Sack", BooleanValue(true));
    Config::SetDefault("ns3::TcpSocketBase::MinRto", TimeValue(m_minRto));
    Config::SetDefault("ns3::TcpSocketBase::RtoBackoff", BooleanValue(m_rtoBackoff));
    Config::SetDefault("ns3::TcpSocket::DataRetries", UintegerValue(100000000));
    Config::SetDefault("ns3::TcpSocket::ConnCount", UintegerValue(100000000));
    // Bids are computed in 10 us slots of the host link; LinkRate is in Mbps.
    Config::SetDefault("ns3::TcpSocketState::LinkRate",
                       DoubleValue(static_cast<double>(m_hostLinkRate.GetBitRate()) / 1e6));
    Config::SetDefault(GetQueueDiscTypeId() + "::MaxSize", QueueSizeValue(QueueSize(m_queueSize)));
}

QueueDiscContainer
DmartHelper::InstallQueues(const NetDeviceContainer& devices, uint32_t overcommit)
{
    TrafficControlHelper tch;
    tch.SetRootQueueDisc(GetQueueDiscTypeId());
    QueueDiscContainer qds = tch.Install(devices);
    for (uint32_t i = 0; i < qds.GetN(); ++i)
    {
        Ptr<QueueDisc> qd = qds.Get(i);
        qd->SetAttribute("ID", UintegerValue(m_nextQueueId++));
        qd->SetAttribute("OverCom", UintegerValue(std::max<uint32_t>(1, overcommit)));
    }
    return qds;
}

void
DmartHelper::InstallHosts(const NodeContainer& hosts) const
{
    for (uint32_t i = 0; i < hosts.GetN(); ++i)
    {
        if (!hosts.Get(i)->GetObject<BidRegistrar>())
        {
            hosts.Get(i)->AggregateObject(CreateObject<BidRegistrar>());
        }
    }
}

void
DmartHelper::WritePriceSamples(const NodeContainer& hosts, const std::string& dir) const
{
    mkdir(dir.c_str(), 0755);
    mkdir((dir + "/AITraces").c_str(), 0755);
    AsciiTraceHelper ascii;
    Ptr<OutputStreamWrapper> stream = ascii.CreateFileStream(dir + "/AITraces/maxbid-0.dat");
    for (uint32_t i = 0; i < hosts.GetN(); ++i)
    {
        Ptr<BidRegistrar> reg = hosts.Get(i)->GetObject<BidRegistrar>();
        if (reg)
        {
            reg->GetRawBidData(stream);
        }
    }
}

} // namespace ns3
