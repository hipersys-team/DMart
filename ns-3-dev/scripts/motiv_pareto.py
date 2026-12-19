#!/usr/bin/env python3
"""Robustness sweep for the motivating example: F1 (slowdown) and F2
(deadline) compete for one link against a stochastic environment bidder
that draws a price uniformly from [0, 1500] each slot.

For every (w1, w2) on a log grid, the two flows' bid tables are solved with
the production solvers (bid_dp.srpt_solve / deadline_solve) against the
matching linear price CDF, then NUM_RUNS randomized runs are simulated.

Metrics per cell:
  F1: p99 slowdown across runs   (SLO met iff p99 <= T1_TARGET_SD,
                                  i.e. P(slowdown <= target) >= 0.99)
  F2: fraction of runs meeting the deadline (SLO met iff >= T2_TARGET_Q)

Figures (PNG + PDF, plus a .npz cache of the sweep):
  motiv_pareto_front.png : F1 p99 slowdown vs F2 meet probability, one
                           point per (w1, w2); Pareto frontier; the SLO
                           target crosshair; star = inversion-chosen w*.
  motiv_pareto_basin.png : (w1, w2) heatmap colored by how many of the two
                           SLOs hold -- the "good basin".

Usage:
  python3 scripts/motiv_pareto.py [--runs N] [--fresh]
"""

import argparse
import os
import sys

import numpy as np
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bid_dp

# ----------------------------- configuration -----------------------------
# Flows are the motiv_example flows scaled x10 with identical ratios
# (SLO structure unchanged): integer slot counts quantize slowdown to
# multiples of 1/size, so larger sizes give a 10x finer outcome lattice
# and a continuous-looking Pareto plane.
T1_SIZE = 150                # slowdown flow, slots
# NOTE: 1.06 (the motiv_example value) allows zero lost slots, which puts
# even the perfect policy knife-edge on the 0.99 quantile vs a uniform
# environment; 1.2 tolerates 3 losses and keeps the SLO attainable.
T1_TARGET_SD = 1.2           # SLO: P(slowdown <= 1.2) >= 0.99
T1_TARGET_P = 0.99

T2_SIZE = 100                # deadline flow, slots
T2_SLACK = 180               # deadline = size + slack
T2_TARGET_Q = 0.9            # SLO: P(meet deadline) >= 0.9

MAX_BID = 1500
# F1's p99 depends (almost) only on w1, so the number of distinct x
# positions in the Pareto plane equals W_STEPS: keep this large.
W_MIN, W_MAX, W_STEPS = 0.01, 100.0, 100
NUM_RUNS = 2000
HORIZON = 1200
SEED = 7

CACHE = os.path.join(HERE, "motiv_pareto_sweep.npz")
LINEAR_CDF = os.path.join(HERE, "motiv_pareto_linear_cdf.txt")


def linear_env():
    """PriceEnv for uniform prices on [0, MAX_BID] (linear CDF)."""
    x = np.arange(0, MAX_BID + 1)
    np.savetxt(LINEAR_CDF, np.column_stack((x, x / float(MAX_BID))),
               delimiter=',', fmt='%.6f')
    return bid_dp.PriceEnv(LINEAR_CDF)


def solve_tables(env, ws):
    """Solve the SRPT and deadline tables once per swept w value."""
    srpt_tabs, dl_tabs = [], []
    for i, w in enumerate(ws):
        _, ba = bid_dp.srpt_solve(env, w)
        srpt_tabs.append(np.maximum(np.asarray(ba, dtype=float), 1.0))
        _, _, ba2, _ = bid_dp.deadline_solve(env, w)
        tab = np.maximum(np.asarray(ba2, dtype=float), 1.0)
        dl_tabs.append(tab.reshape(bid_dp.DL_MAX_FCT + 1, bid_dp.DL_MAX_DL + 1))
        print("solved tables %d/%d (w=%.3f)" % (i + 1, len(ws), w), flush=True)
    return srpt_tabs, dl_tabs


def simulate(tab1, tab2, runs, rng):
    """Vectorized runs of one (w1, w2) cell.

    Returns (F1 p99 slowdown, F1 P(sd<=target), F2 P(meet), F2 p90 lateness)
    where lateness = completion time / deadline; runs where F2 is halted
    (slack exhausted, same as the simulator) are credited the best case
    (halt time + remaining slots), which keeps the metric continuous.

    Auction per slot: env price ~ uniform integers [0, MAX_BID]; a flow
    beats the environment only with bid > price (the strict 'price < bid'
    rule the DP models); F1 wins bid ties against F2.
    """
    rem1 = np.full(runs, T1_SIZE, dtype=np.int64)
    rem2 = np.full(runs, T2_SIZE, dtype=np.int64)
    slack = np.full(runs, T2_SLACK, dtype=np.int64)
    alive2 = np.ones(runs, dtype=bool)
    done1 = np.zeros(runs, dtype=np.int64)
    end2 = np.zeros(runs, dtype=np.int64)   # finish or halt time

    n1 = len(tab1) - 1
    for t in range(HORIZON):
        act1 = rem1 > 0
        act2 = (rem2 > 0) & alive2
        if not (act1.any() or act2.any()):
            break
        b1 = np.where(act1, tab1[np.minimum(rem1, n1)], -1.0)
        b2 = np.where(act2,
                      tab2[np.minimum(rem2, bid_dp.DL_MAX_FCT),
                           np.minimum(slack, bid_dp.DL_MAX_DL)], -1.0)
        price = rng.integers(0, MAX_BID + 1, runs)
        f1w = act1 & (b1 > price) & (b1 >= b2)
        f2w = act2 & (b2 > price) & (b2 > b1)

        rem1 -= f1w
        done1[(rem1 == 0) & (done1 == 0)] = t + 1
        rem2 -= f2w
        lost2 = act2 & ~f2w
        slack -= lost2
        halted = alive2 & (slack <= 0) & (rem2 > 0)
        alive2 &= ~halted
        end2[halted] = t + 1
        end2[(rem2 == 0) & (end2 == 0)] = t + 1

    # unfinished runs get the finite worst case so p99 stays well defined
    sd = np.where(done1 > 0, done1 / float(T1_SIZE), HORIZON / float(T1_SIZE))
    p99 = float(np.percentile(sd, 100 * T1_TARGET_P))
    p_1 = float(np.mean(sd <= T1_TARGET_SD + 1e-9))
    q_2 = float(np.mean((rem2 == 0)))
    end2[end2 == 0] = HORIZON
    deadline = float(T2_SIZE + T2_SLACK)
    lat = (end2 + rem2) / deadline          # rem2 == 0 for finished runs
    lat90 = float(np.percentile(lat, 100 * T2_TARGET_Q))
    return p99, p_1, q_2, lat90


def run_sweep(runs):
    env = linear_env()
    ws = np.geomspace(W_MIN, W_MAX, W_STEPS)
    srpt_tabs, dl_tabs = solve_tables(env, ws)

    rng = np.random.default_rng(SEED)
    p99 = np.zeros((W_STEPS, W_STEPS))
    p1 = np.zeros((W_STEPS, W_STEPS))
    q2 = np.zeros((W_STEPS, W_STEPS))
    lat90 = np.zeros((W_STEPS, W_STEPS))
    for i in range(W_STEPS):          # w1 index
        for j in range(W_STEPS):      # w2 index
            p99[i, j], p1[i, j], q2[i, j], lat90[i, j] = simulate(
                srpt_tabs[i], dl_tabs[j], runs, rng)
        print("swept w1 %d/%d" % (i + 1, W_STEPS), flush=True)

    # the pipeline's own choice of weights, same inversion as production
    w1s, a1 = bid_dp.slo_invert_srpt(env, T1_SIZE, T1_TARGET_SD)
    w2s, a2 = bid_dp.slo_invert_deadline(env, T2_SIZE, T2_SLACK - 2, T2_TARGET_Q)
    print("inversion: w1*=%.3f (P=%.3f)  w2*=%.3f (Q=%.3f)" % (w1s, a1, w2s, a2))
    _, ba = bid_dp.srpt_solve(env, w1s)
    t1s = np.maximum(np.asarray(ba, dtype=float), 1.0)
    _, _, ba2, _ = bid_dp.deadline_solve(env, w2s)
    t2s = np.maximum(np.asarray(ba2, dtype=float), 1.0).reshape(
        bid_dp.DL_MAX_FCT + 1, bid_dp.DL_MAX_DL + 1)
    star = simulate(t1s, t2s, runs, rng)

    np.savez(CACHE, ws=ws, p99=p99, p1=p1, q2=q2, lat90=lat90,
             star=np.array(star), wstar=np.array([w1s, w2s]))
    return ws, p99, p1, q2, lat90, star, (w1s, w2s)


def pareto_front(x, y):
    """Non-dominated set for (min x, min y); returns sorted frontier."""
    order = np.argsort(x)
    fx, fy = [], []
    best = np.inf
    for k in order:
        if y[k] < best:
            best = y[k]
            fx.append(x[k])
            fy.append(y[k])
    return np.array(fx), np.array(fy)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=NUM_RUNS)
    ap.add_argument("--fresh", action="store_true",
                    help="ignore the cached sweep and recompute")
    args = ap.parse_args()

    if os.path.exists(CACHE) and not args.fresh and \
            "lat90" in np.load(CACHE).files:
        d = np.load(CACHE)
        ws, p99, p1, q2, lat90 = d["ws"], d["p99"], d["p1"], d["q2"], d["lat90"]
        star, wstar = d["star"], d["wstar"]
        print("loaded cached sweep from %s (use --fresh to recompute)" % CACHE)
    else:
        ws, p99, p1, q2, lat90, star, wstar = run_sweep(args.runs)

    ok1 = p1 >= T1_TARGET_P - 1e-9
    ok2 = q2 >= T2_TARGET_Q - 1e-9
    both = ok1 & ok2
    print("cells meeting F1 SLO: %.0f%%, F2 SLO: %.0f%%, both: %.0f%%"
          % (100 * ok1.mean(), 100 * ok2.mean(), 100 * both.mean()))

    # ------------------------- Pareto plane -------------------------
    # x: F1 tail slowdown (lower = better). y: F2 p90 completion time
    # normalized by its deadline (lower = better; <= 1.0 means the
    # deadline SLO holds at the 90th percentile). Both axes are
    # continuous, so the tradeoff shows as a genuine frontier curve.
    fig, ax = plt.subplots(figsize=(6.4, 4.6))
    x = p99.ravel()
    y = lat90.ravel()
    cols = np.where(both.ravel(), "#1e9e3e",
                    np.where(ok2.ravel(), "#5BC8F5",
                             np.where(ok1.ravel(), "#FFC000", "#c0c0c0")))
    ax.scatter(x, y, s=14, c=cols, alpha=0.55, edgecolors="none", zorder=3)
    fx, fy = pareto_front(x, y)
    ax.step(fx, fy, where="post", color="black", lw=1.8, zorder=4,
            label="Pareto frontier")
    ax.axvline(T1_TARGET_SD, color="#FFC000", ls="--", lw=1.4)
    ax.axhline(1.0, color="#1F4E5F", ls="--", lw=1.4)
    ax.scatter([star[0]], [star[3]], marker="*", s=260,
               color="#e02020", edgecolors="black", linewidths=0.8, zorder=5,
               label="inversion-chosen $w^*$")
    ax.set_xscale("log")
    from matplotlib.ticker import FuncFormatter
    ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: "%g" % v))
    ax.set_xlabel("F$_1$ p99 slowdown  ($\\leftarrow$ better)", fontsize=13)
    ax.set_ylabel("F$_2$ p90 FCT / deadline  ($\\downarrow$ better)",
                  fontsize=13)
    ax.tick_params(labelsize=11)
    ax.legend(fontsize=10, loc="upper right", frameon=False)
    ax.set_title("Each dot = one $(w_1, w_2)$; green = both SLOs met",
                 fontsize=11)
    fig.tight_layout()
    out = os.path.join(HERE, "motiv_pareto_front.png")
    fig.savefig(out, dpi=300, bbox_inches="tight")
    fig.savefig(out.replace(".png", ".pdf"), bbox_inches="tight")
    print("wrote %s" % out)

    # ------------------------- basin heatmap -------------------------
    fig2, ax2 = plt.subplots(figsize=(5.6, 4.6))
    level = ok1.astype(int) + 2 * ok2.astype(int)   # 0 none,1 F1,2 F2,3 both
    from matplotlib.colors import ListedColormap
    cmap = ListedColormap(["#d9d9d9", "#FFC000", "#5BC8F5", "#1e9e3e"])
    ax2.imshow(level.T, origin="lower", cmap=cmap, vmin=0, vmax=3,
               extent=[0, len(ws), 0, len(ws)], aspect="auto")
    ticks = range(0, len(ws), max(1, len(ws) // 6))
    ax2.set_xticks([k + 0.5 for k in ticks])
    ax2.set_xticklabels(["%.2f" % ws[k] for k in ticks], fontsize=10)
    ax2.set_yticks([k + 0.5 for k in ticks])
    ax2.set_yticklabels(["%.2f" % ws[k] for k in ticks], fontsize=10)
    ax2.set_xlabel("$w_1$ (F$_1$ weight)", fontsize=13)
    ax2.set_ylabel("$w_2$ (F$_2$ weight)", fontsize=13)
    i1 = np.searchsorted(ws, wstar[0])
    j2 = np.searchsorted(ws, wstar[1])
    ax2.scatter([i1 + 0.5], [j2 + 0.5], marker="*", s=260, color="#e02020",
                edgecolors="black", linewidths=0.8)
    handles = [plt.Rectangle((0, 0), 1, 1, color=c)
               for c in ("#d9d9d9", "#FFC000", "#5BC8F5", "#1e9e3e")]
    ax2.legend(handles, ["none", "F$_1$ only", "F$_2$ only", "both"],
               fontsize=9, loc="lower right", framealpha=0.9)
    ax2.set_title("SLOs met across the $(w_1, w_2)$ sweep", fontsize=11)
    fig2.tight_layout()
    out2 = os.path.join(HERE, "motiv_pareto_basin.png")
    fig2.savefig(out2, dpi=300, bbox_inches="tight")
    fig2.savefig(out2.replace(".png", ".pdf"), bbox_inches="tight")
    print("wrote %s" % out2)

    plt.show()


if __name__ == "__main__":
    main()
