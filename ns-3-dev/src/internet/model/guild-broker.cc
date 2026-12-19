/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "guild-broker.h"

#include "ns3/log.h"

#include <fstream>
#include <sstream>

namespace ns3
{

NS_LOG_COMPONENT_DEFINE("GuildBroker");

bool GuildBroker::m_loaded = false;
std::map<uint8_t, std::vector<GuildBroker::Entry>> GuildBroker::m_bank;

static const char* g_manifestPath = "src/internet/model/guild_manifest.csv";

void
GuildBroker::LoadManifest()
{
    if (m_loaded)
    {
        return;
    }
    m_loaded = true;

    std::ifstream f(g_manifestPath);
    if (!f.is_open())
    {
        NS_LOG_INFO("No guild manifest at " << g_manifestPath
                                            << "; legacy single-table mode");
        return;
    }

    std::string line;
    std::getline(f, line); // header
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::stringstream ss(line);
        std::string cls;
        std::string tok;
        Entry e;
        std::getline(ss, cls, ',');
        std::getline(ss, tok, ',');
        uint16_t idx = static_cast<uint16_t>(std::stoi(tok));
        std::getline(ss, tok, ',');
        e.w = std::stod(tok);
        std::getline(ss, tok, ',');
        e.cRef = std::stod(tok);
        std::getline(ss, tok, ',');
        e.qRef = std::stod(tok);

        uint8_t ftype = (cls == "srpt") ? 1 : 2;
        auto& v = m_bank[ftype];
        if (v.size() <= idx)
        {
            v.resize(idx + 1);
        }
        v[idx] = e;

        // Load full C(fs, slack) cost array for deadline tables
        if (ftype == 2)
        {
            std::string cpath = "src/internet/model/dl_cost_w" + std::to_string(idx) + ".csv";
            std::ifstream cf(cpath);
            if (cf.is_open())
            {
                e.costTable.assign(DL_TABLE_DIM * DL_TABLE_DIM, 0.0);
                std::string cline;
                while (std::getline(cf, cline))
                {
                    if (cline.empty() || cline[0] == '#') continue;
                    std::stringstream cs(cline);
                    std::string t;
                    std::getline(cs, t, ','); uint32_t fs  = static_cast<uint32_t>(std::stod(t));
                    std::getline(cs, t, ','); uint32_t sl  = static_cast<uint32_t>(std::stod(t));
                    std::getline(cs, t, ','); double   cost = std::stod(t);
                    if (fs < DL_TABLE_DIM && sl < DL_TABLE_DIM)
                    {
                        e.costTable[fs * DL_TABLE_DIM + sl] = cost;
                    }
                }
                v[idx] = e; // re-assign with costTable populated
            }
            else
            {
                NS_LOG_WARN("No cost table at " << cpath << "; falling back to cRef for deadline admission");
            }
        }
    }
    NS_LOG_INFO("Guild manifest loaded: " << m_bank[1].size() << " srpt + "
                                          << m_bank[2].size() << " deadline tables");
}

bool
GuildBroker::HasBank(uint8_t ftype)
{
    LoadManifest();
    auto it = m_bank.find(ftype);
    return it != m_bank.end() && !it->second.empty();
}

uint16_t
GuildBroker::AdmitFlow(uint8_t ftype, uint32_t fsn, uint32_t slack_N, double budget)
{
    LoadManifest();
    auto it = m_bank.find(ftype);
    if (it == m_bank.end() || it->second.empty())
    {
        return 0;
    }
    // Pick the most aggressive entitlement whose expected total spend fits
    // the flow's budget. If even the cheapest doesn't fit, use the cheapest.
    const auto& v = it->second;
    uint16_t best = 0;
    for (uint16_t k = 0; k < v.size(); ++k)
    {
        double spend = 0.0;
        if (ftype == 2 && !v[k].costTable.empty())
        {
            // Deadline: exact C[fsn][slack_N] lookup from DP evaluation
            uint32_t row = std::min(fsn,    DL_TABLE_DIM - 1);
            uint32_t col = std::min(slack_N, DL_TABLE_DIM - 1);
            spend = v[k].costTable[row * DL_TABLE_DIM + col];
        }
        else
        {
            // SRPT (constant-bid): fsn * E[pay|win] is exact.
            // Also used as fallback if cost table is missing.
            spend = fsn * v[k].cRef;
        }
        if (spend <= budget)
        {
            best = k;
        }
    }
    return best;
}

std::string
GuildBroker::TablePath(uint8_t ftype, uint16_t index)
{
    std::string base =
        (ftype == 1) ? "srpt_bid_strategy" : "dl_bid_strategy";
    if (!HasBank(ftype))
    {
        return "src/internet/model/" + base + "_0.csv";
    }
    return "src/internet/model/" + base + "_w" + std::to_string(index) + ".csv";
}

} // namespace ns3
