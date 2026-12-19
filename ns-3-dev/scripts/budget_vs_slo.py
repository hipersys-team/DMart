#!/usr/bin/env python3
"""Required budget and entitlement as a function of SLO tightness.

For one flow (you pick class / size / slack range below) and the observed
price distribution (ewma_bid_cdf.txt), sweep the SLO target and, at each
point, invert the cheapest policy that meets it -- exactly the way
bid_dp._solve_slo_spec does for admission. Two panels come out:

  left : required budget  = expected total spend of that cheapest policy
  right: entitlement      = inverted weight w (scaled like the run logs:
         w*BASE_PENALTY for SRPT, w*BASE_REWARD for deadline, raw w minbw)

Reading it: the budget curve is the market's price sheet for this flow --
what a tenant must be willing to pay for each level of service. Where the
curve blows up, the SLO stops being purchasable at current prices.

  FLOW_TYPE 1 (SRPT):     x-axis = target slowdown           (tighter = left)
  FLOW_TYPE 2 (deadline): x-axis = deadline-met prob target  (tighter = right)
                          size and slack are fixed (T2_SLACK)
  FLOW_TYPE 3 (min-bw):   x-axis = bandwidth share           (tighter = right)

Deadline inversion runs a full DP per sweep point; expect ~1 min per point.

Usage: python3 scripts/budget_vs_slo.py   (edit the block below first)
"""

import os
import sys

import numpy as np
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bid_dp  # noqa: E402

# ---------------------------------------------------------------------------
# Edit these
# ---------------------------------------------------------------------------

CDF_PATH = os.path.join(HERE, "..", "ewma_bid_cdf.txt")

FLOW_TYPE = 2          # 1 SRPT / 2 deadline / 3 min-bw
SIZE_SLOTS = 10        # flow size (types 1 and 2; type 3 uses it for cost)

# type 1: sweep of target slowdowns (min, max inclusive, step)
T1_SD_MIN, T1_SD_MAX, T1_SD_STEP = 1.05, 3.0, 0.10

# type 2: size and slack are fixed (deadline = size + slack); the swept SLO
# is the deadline-met probability target.
T2_SLACK = 10
T2_Q_MIN, T2_Q_MAX, T2_Q_STEP = 0.50, 0.999, 0.05

# type 3: sweep of bandwidth fractions (min, max inclusive, step)
T3_BW_MIN, T3_BW_MAX, T3_BW_STEP = 0.01, 0.30, 0.01

T1_SLOWDOWNS = np.round(np.arange(T1_SD_MIN, T1_SD_MAX + 1e-9, T1_SD_STEP), 4)
# include T2_Q_MAX even if the step does not land on it exactly
T2_QS = sorted(set(np.round(np.arange(T2_Q_MIN, T2_Q_MAX + 1e-9, T2_Q_STEP), 4))
               | {round(T2_Q_MAX, 4)})
T3_BWS = np.round(np.arange(T3_BW_MIN, T3_BW_MAX + 1e-9, T3_BW_STEP), 4)

OUT_PNG = os.path.join(HERE, "budget_vs_slo.png")

# ---------------------------------------------------------------------------


def sweep(env):
    """Returns (x, label, tight_left, budgets, entitlements)."""
    xs, budgets, ents = [], [], []

    if FLOW_TYPE == 1:
        for sd in T1_SLOWDOWNS:
            w, act = bid_dp.slo_invert_srpt(env, SIZE_SLOTS, float(sd))
            X, ba2 = bid_dp.srpt_solve(env, w)
            cost = bid_dp._srpt_expected_cost(env, ba2, SIZE_SLOTS)
            xs.append(sd)
            budgets.append(cost)
            ents.append(w * bid_dp.BASE_PENALTY)
            print("slowdown<=%.2f: w=%.0f cost=%.0f attain=%.3f"
                  % (sd, ents[-1], cost, act), flush=True)
        return xs, "Target slowdown", True, budgets, ents

    if FLOW_TYPE == 2:
        for q in T2_QS:
            w, act = bid_dp.slo_invert_deadline(
                env, SIZE_SLOTS, T2_SLACK - 1, float(q))
            X, Y, ba, Vs = bid_dp.deadline_solve(env, w)
            Q, C = bid_dp.deadline_eval(env, ba)
            cost = C[bid_dp.deadline_entry(SIZE_SLOTS, T2_SLACK - 1)]
            xs.append(q)
            budgets.append(cost)
            ents.append(w * bid_dp.BASE_REWARD)
            print("target_q=%.3f: w=%.0f cost=%.0f Q=%.4f"
                  % (q, ents[-1], cost, act), flush=True)
        return xs, "Deadline-met probability target", False, budgets, ents

    if FLOW_TYPE == 3:
        for bw in T3_BWS:
            w, act = bid_dp.slo_invert_minbw(env, float(bw))
            R, ba = bid_dp.minbw_solve(env, w)
            Q, C, wr = bid_dp.minbw_eval(env, ba, float(bw), return_wr=True)
            cost = SIZE_SLOTS * (C / wr) if wr > 1e-9 else float("inf")
            xs.append(bw)
            budgets.append(cost)
            ents.append(w)
            print("bw>=%.3f: w=%.0f cost=%.0f attain=%.3f"
                  % (bw, w, cost, act), flush=True)
        return xs, "Min bandwidth share", False, budgets, ents

    raise ValueError("FLOW_TYPE must be 1, 2 or 3")


def main():
    env = bid_dp.PriceEnv(CDF_PATH)
    print("price env: avg price %.1f" % env.avg_price, flush=True)

    xs, xlabel, tight_left, budgets, ents = sweep(env)

    fig, (axb, axe) = plt.subplots(1, 2, figsize=(10, 4))
    title = {1: "SRPT flow, %d slots" % SIZE_SLOTS,
             2: "Deadline flow, %d slots, slack %d" % (SIZE_SLOTS, T2_SLACK),
             3: "Min-bw flow, %d slots" % SIZE_SLOTS}[FLOW_TYPE]

    axb.plot(xs, budgets, "o-", color="#0072b2", lw=2, ms=5)
    axb.set_xlabel(xlabel, fontsize=12)
    axb.set_ylabel("Required budget (exp. total spend)", fontsize=12)
    axb.grid(alpha=0.3)

    axe.plot(xs, ents, "s-", color="#d55e00", lw=2, ms=5)
    axe.set_xlabel(xlabel, fontsize=12)
    axe.set_ylabel("Entitlement (inverted w)", fontsize=12)
    axe.grid(alpha=0.3)

    note = "tighter SLO \u2190" if tight_left else "\u2192 tighter SLO"
    for ax in (axb, axe):
        ax.set_title(title + "   [" + note + "]", fontsize=11)

    fig.tight_layout()
    fig.savefig(OUT_PNG, dpi=200, bbox_inches="tight")
    print("wrote", OUT_PNG)
    plt.show()


if __name__ == "__main__":
    main()
