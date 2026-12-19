/*
 * Copyright (c) 2025 Massachusetts Institute of Technology (DMart authors)
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

/*
 * Runtime half of the market guild.
 *
 * The offline half (scripts/bid_dp.py bank) pre-solves bidding policies for
 * a grid of entitlement weights w and writes:
 *   src/internet/model/{dl,srpt}_bid_strategy_w<k>.csv   (policy tables)
 *   src/internet/model/dl_cost_w<k>.csv                  (full C(fs,slack) arrays)
 *   src/internet/model/guild_manifest.csv                (admission data)
 *
 * At flow admission the broker maps (flow class, size, slack, budget) to the
 * most aggressive pre-solved deadline policy whose exact expected spend
 * C[fsn][slack_N] fits the budget. For SRPT the constant-bid property means
 * the old per-slot cost is still exact, so SRPT keeps the original path.
 *
 * If no manifest exists the broker reports no bank and callers fall back to
 * the legacy single-table behaviour (dl/srpt_bid_strategy_0.csv).
 */

#ifndef GUILD_BROKER_H
#define GUILD_BROKER_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ns3
{

class GuildBroker
{
  public:
    // ftype matches the market flow types: 1 = SRPT/short, 2 = deadline
    static bool HasBank(uint8_t ftype);
    // deadline: pass actual slack_N so exact C[fsn][slack_N] is used
    // srpt:     slack_N is ignored (constant-bid policy; fsn * perSlotCost is exact)
    static uint16_t AdmitFlow(uint8_t ftype, uint32_t fsn, uint32_t slack_N, double budget);
    static std::string TablePath(uint8_t ftype, uint16_t index);

  private:
    static const uint32_t DL_TABLE_DIM = 201; // must match DP DL_MAX_DL+1

    struct Entry
    {
        double w;
        double cRef;   // C[size_ref][slack_ref] stored in manifest (informational only)
        double qRef;
        // full C(fs, slack) array loaded from dl_cost_w<k>.csv; empty for SRPT
        std::vector<double> costTable; // size DL_TABLE_DIM * DL_TABLE_DIM, row-major [fs][slack]
    };

    static void LoadManifest();

    static bool m_loaded;
    static std::map<uint8_t, std::vector<Entry>> m_bank;
};

} // namespace ns3

#endif // GUILD_BROKER_H
