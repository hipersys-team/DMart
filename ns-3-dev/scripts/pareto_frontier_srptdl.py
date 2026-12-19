#!/usr/bin/env python3
"""Pareto frontier for an SRPT + deadline mixture on a single link.

Flow-level analogue of the ns-3 scratch simulator, cheap enough to sweep:

  * Flow sizes are drawn from the same CDF/ files the scratch simulator
    loads (websearch/long for the SRPT class via SHORT_PERCENT, the
    deadline CDF for the deadline class).
  * Arrivals are Poisson: exponential inter-arrivals with mean
    mean_flow_size_slots / LOAD, mirroring the interArrivalTimeRv setup.
  * Deadline flows get deadline = ideal FCT + CRIT_US of slack (the
    scratch simulator uses crit = 200 us, i.e. 20 slots), are halted when
    the slack is exhausted, and count as missed.
  * One auction per 10 us slot: every live flow bids from its bid table
    (srpt_solve / deadline_solve against the trained price CDF), the
    highest bidder transmits one slot; ties go to the earliest arrival.

Sweep: a 2-D log grid over (w_srpt, w_dl); set the min/max/steps for each
axis below. Each cell reports the average slowdown of SRPT flows and the
% of deadline flows that missed, averaged over SEEDS workloads (the same
workloads are reused across cells, so they are directly comparable).

Output: pareto_srptdl.png/.pdf + a .npz cache of the sweep.

Usage:
  python3 scripts/pareto_frontier_srptdl.py [--fresh] [--seeds N]
"""

import argparse
import os
import sys

import numpy as np
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)                      # ns-3-dev/
sys.path.insert(0, HERE)
import bid_dp

# ----------------------------- parameters -----------------------------
NUM_FLOWS = 1000          # flows per workload
LOAD = 0.8               # offered load on the link
SL_PERCENT = 0.9         # SRPT (slowdown) class share of arrivals
DL_PERCENT = 0.1         # deadline class share of arrivals
SHORT_PERCENT = 1      # within SRPT class: websearch vs long CDF

LINK_MBPS = 50000.0      # scratch simulator link_capacity
SLOT_BYTES = LINK_MBPS * 1.25          # bytes served per 10 us slot
CRIT_US = 200.0          # scratch simulator deadline slack (crit)
CRIT_SLOTS = int(round(CRIT_US / 10.0))

# bivariate colormap anchors: dot color = white pulled toward
# CMAP_SRPT_COLOR with w_srpt and toward CMAP_DL_COLOR with w_dl
# (dark = both large). GAMMA < 1 boosts saturation of small weights.
#CMAP_SRPT_COLOR = "#0072b2"    # blue (colorblind-safe)
#CMAP_DL_COLOR = "#d55e00"      # vermillion
CMAP_SRPT_COLOR = "#56B4E9"   # sky blue
CMAP_DL_COLOR   = "#E69F00"   # orange
CMAP_GAMMA = 0.75

# sweep grid: log-spaced, per-axis min / max / number of steps
W_SRPT_MIN, W_SRPT_MAX, W_SRPT_STEPS = 0.1, 2.0, 30
W_DL_MIN, W_DL_MAX, W_DL_STEPS = 0.1, 2.0, 30
SEEDS = 5
MAX_SLOTS = 500000       # hard safety cap per run

CDF_DIR = os.path.join(ROOT, "CDF")
CACHE = os.path.join(HERE, "pareto_srptdl_sweep.npz")


# ----------------------------- workload gen -----------------------------
class SizeCdf:
    """Interpolated empirical CDF, same semantics as ns-3's
    EmpiricalRandomVariable with Interpolate=true. The mean uses the same
    right-endpoint sum LoadCdfFromFile computes (meanfs)."""

    def __init__(self, path):
        pts = np.loadtxt(path, delimiter=',')
        self.v = pts[:, 0]
        self.c = pts[:, 1]
        self.mean = float(np.sum(np.diff(np.insert(self.c, 0, 0.0)) * self.v))

    def sample(self, rng, n):
        return np.interp(rng.random(n), self.c, self.v)


def gen_workload(seed):
    """Returns (arrival_slot, size_slots, is_dl) arrays sorted by arrival."""
    rng = np.random.default_rng(seed)
    ws = SizeCdf(os.path.join(CDF_DIR, "websearch_cdf.txt"))
    lg = SizeCdf(os.path.join(CDF_DIR, "long_cdf.txt"))
    dl = SizeCdf(os.path.join(CDF_DIR, "deadline_cdf.txt"))

    tot = SL_PERCENT + DL_PERCENT
    sl_f, dl_f = SL_PERCENT / tot, DL_PERCENT / tot
    mean_bytes = sl_f * (SHORT_PERCENT * ws.mean +
                         (1.0 - SHORT_PERCENT) * lg.mean) + dl_f * dl.mean
    ia_mean_slots = (mean_bytes / SLOT_BYTES) / LOAD

    arrival = np.cumsum(rng.exponential(ia_mean_slots, NUM_FLOWS))
    arrival = np.floor(arrival).astype(np.int64)

    is_dl = rng.random(NUM_FLOWS) < dl_f
    n_dl = int(is_dl.sum())
    n_sl = NUM_FLOWS - n_dl
    sizes = np.zeros(NUM_FLOWS)
    short = rng.random(n_sl) < SHORT_PERCENT
    sl_sizes = np.where(short, ws.sample(rng, n_sl), lg.sample(rng, n_sl))
    sizes[~is_dl] = sl_sizes
    sizes[is_dl] = dl.sample(rng, n_dl)
    size_slots = np.maximum(1, np.ceil(sizes / SLOT_BYTES)).astype(np.int64)
    return arrival, size_slots, is_dl


# ----------------------------- bid tables -----------------------------
PRICE_MAX = 1000


def price_env():
    # uniform prices on [0, PRICE_MAX] (linear CDF)
    path = os.path.join(HERE, "pareto_srptdl_linear_cdf.txt")
    x = np.arange(0, PRICE_MAX + 1)
    np.savetxt(path, np.column_stack((x, x / float(PRICE_MAX))),
               delimiter=',', fmt='%.6f')
    print("price env: uniform [0, %d]" % PRICE_MAX)
    return bid_dp.PriceEnv(path)


def solve_tables(env, w_srpt_grid, w_dl_grid):
    srpt_tabs = []
    for i, w in enumerate(w_srpt_grid):
        _, ba = bid_dp.srpt_solve(env, w)
        srpt_tabs.append(np.maximum(np.asarray(ba, dtype=float), 1.0))
        print("solved srpt table %d/%d (w=%.3f)"
              % (i + 1, len(w_srpt_grid), w), flush=True)
    dl_tabs = []
    for i, w in enumerate(w_dl_grid):
        _, _, ba2, _ = bid_dp.deadline_solve(env, w)
        tab = np.maximum(np.asarray(ba2, dtype=float), 1.0)
        dl_tabs.append(tab.reshape(bid_dp.DL_MAX_FCT + 1, bid_dp.DL_MAX_DL + 1))
        print("solved dl table %d/%d (w=%.3f)"
              % (i + 1, len(w_dl_grid), w), flush=True)
    return srpt_tabs, dl_tabs


# ----------------------------- simulator -----------------------------
def simulate(workload, srpt_tab, dl_tab):
    """One auction per slot; highest bid wins, tie -> earliest arrival.
    Returns (mean SRPT slowdown, % deadline flows missed)."""
    arrival, size, is_dl = workload
    n = len(size)
    rem = size.copy()
    slack = np.full(n, CRIT_SLOTS, dtype=np.int64)
    halted = np.zeros(n, dtype=bool)
    finish = np.full(n, -1, dtype=np.int64)

    n_srpt_max = len(srpt_tab) - 1
    t = int(arrival.min())
    pending = n
    while pending > 0 and t < MAX_SLOTS:
        live = (arrival <= t) & (rem > 0) & ~halted
        if not live.any():
            # idle link: jump to the next arrival among unfinished flows
            future = arrival[(rem > 0) & ~halted]
            if len(future) == 0:
                break
            t = int(future.min())
            continue

        idx = np.flatnonzero(live)
        bids = np.where(
            is_dl[idx],
            dl_tab[np.minimum(rem[idx], bid_dp.DL_MAX_FCT),
                   np.minimum(slack[idx], bid_dp.DL_MAX_DL)],
            srpt_tab[np.minimum(rem[idx], n_srpt_max)])
        win = idx[int(np.argmax(bids))]      # argmax tie -> lowest index

        rem[win] -= 1
        if rem[win] == 0:
            finish[win] = t + 1
            pending -= 1
        losers = idx[(idx != win) & is_dl[idx]]
        slack[losers] -= 1
        newly_halted = losers[slack[losers] <= 0]
        halted[newly_halted] = True
        pending -= len(newly_halted)
        t += 1

    srpt_mask = ~is_dl & (finish > 0)
    sd = (finish[srpt_mask] - arrival[srpt_mask]) / size[srpt_mask].astype(float)
    mean_sd = float(np.mean(sd)) if srpt_mask.any() else np.nan
    n_dl = int(is_dl.sum())
    missed = int((is_dl & (halted | (finish < 0))).sum())
    pct_missed = 100.0 * missed / n_dl if n_dl else np.nan
    return mean_sd, pct_missed


# ----------------------------- sweep -----------------------------
def run_sweep(seeds):
    env = price_env()
    w_srpt_grid = np.geomspace(W_SRPT_MIN, W_SRPT_MAX, W_SRPT_STEPS)
    w_dl_grid = np.geomspace(W_DL_MIN, W_DL_MAX, W_DL_STEPS)
    srpt_tabs, dl_tabs = solve_tables(env, w_srpt_grid, w_dl_grid)
    workloads = [gen_workload(1000 + s) for s in range(seeds)]

    sd = np.zeros((W_SRPT_STEPS, W_DL_STEPS))
    miss = np.zeros((W_SRPT_STEPS, W_DL_STEPS))
    for i in range(W_SRPT_STEPS):
        for j in range(W_DL_STEPS):
            r = [simulate(wl, srpt_tabs[i], dl_tabs[j]) for wl in workloads]
            sd[i, j] = np.mean([x[0] for x in r])
            miss[i, j] = np.mean([x[1] for x in r])
        print("swept w_srpt %d/%d" % (i + 1, W_SRPT_STEPS), flush=True)

    np.savez(CACHE, w_srpt=w_srpt_grid, w_dl=w_dl_grid, sd=sd, miss=miss)
    return w_srpt_grid, w_dl_grid, sd, miss


def pareto_front(x, y):
    """Non-dominated set for (min x, min y)."""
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
    ap.add_argument("--seeds", type=int, default=SEEDS)
    ap.add_argument("--fresh", action="store_true")
    args = ap.parse_args()

    if os.path.exists(CACHE) and not args.fresh and \
            "w_srpt" in np.load(CACHE).files:
        d = np.load(CACHE)
        w_srpt_grid, w_dl_grid = d["w_srpt"], d["w_dl"]
        sd, miss = d["sd"], d["miss"]
        print("loaded cached sweep from %s (use --fresh to recompute)" % CACHE)
    else:
        w_srpt_grid, w_dl_grid, sd, miss = run_sweep(args.seeds)

    fig, ax = plt.subplots(figsize=(6.4, 4.6))
    x = sd.ravel()
    y = miss.ravel()

    # Bivariate colors carrying BOTH weights (log position within each
    # sweep range): white = both small, CMAP_SRPT_COLOR = srpt-heavy,
    # CMAP_DL_COLOR = dl-heavy, dark = both big.
    def norm_log(vals, grid):
        lo, hi = np.log(grid.min()), np.log(grid.max())
        return (np.log(vals) - lo) / (hi - lo) if hi > lo else vals * 0
    U = norm_log(w_srpt_grid, w_srpt_grid)          # per grid point
    V = norm_log(w_dl_grid, w_dl_grid)
    UU, VV = np.meshgrid(U, V, indexing="ij")       # (srpt, dl) cells

    from matplotlib.colors import to_rgb
    c_srpt = np.array(to_rgb(CMAP_SRPT_COLOR))
    c_dl = np.array(to_rgb(CMAP_DL_COLOR))

    def bivar_rgb(u, v):
        u = np.asarray(u)[..., None] ** CMAP_GAMMA
        v = np.asarray(v)[..., None] ** CMAP_GAMMA
        return np.clip(1.0 - u * (1.0 - c_srpt) - v * (1.0 - c_dl), 0.0, 1.0)

    colors = bivar_rgb(UU.ravel(), VV.ravel())

    # frontier as a soft highlight band behind the dots
    fx, fy = pareto_front(x, y)
    ax.step(fx, fy, where="post", color="#9e9e9e", lw=7, alpha=0.35,
            solid_capstyle="round", zorder=2, label="Pareto frontier")
    ax.scatter(x, y, s=34, c=colors, alpha=0.9,
               edgecolors="#555555", linewidths=0.3, zorder=3)

    # 2-D colormap legend inside the plot: the (w_srpt, w_dl) plane itself.
    # Square on screen, draggable with the mouse in the interactive window.
    pos = ax.get_position()
    ax_aspect = (pos.width * fig.get_figwidth()) / \
                (pos.height * fig.get_figheight())
    lw_frac = 0.14
    axl = ax.inset_axes([0.72, 0.60, lw_frac, lw_frac * ax_aspect])
    gu = np.linspace(0, 1, 64)
    img = bivar_rgb(*np.meshgrid(gu, gu, indexing="ij"))
    # imshow rows = y axis, so transpose: x = w_srpt, y = w_dl
    axl.imshow(np.transpose(img, (1, 0, 2)), origin="lower",
               extent=[0, 1, 0, 1], aspect="auto")
    axl.set_xticks([0, 1])
    axl.set_xticklabels(["%.2g" % w_srpt_grid.min(),
                         "%.2g" % w_srpt_grid.max()], fontsize=7)
    axl.set_yticks([0, 1])
    axl.set_yticklabels(["%.2g" % w_dl_grid.min(),
                         "%.2g" % w_dl_grid.max()], fontsize=7)
    axl.set_xlabel("$w_{srpt}$", fontsize=9, labelpad=0)
    axl.set_ylabel("$w_{dl}$", fontsize=9, labelpad=-10)
    axl.tick_params(length=2)

    # drag the legend heatmap with the mouse
    drag = {"at": None}

    def _press(ev):
        if ev.inaxes is axl and ev.x is not None:
            bb = axl.get_position()
            drag["at"] = (ev.x / fig.bbox.width - bb.x0,
                          ev.y / fig.bbox.height - bb.y0)

    def _move(ev):
        if drag["at"] is not None and ev.x is not None:
            bb = axl.get_position()
            axl.set_position([ev.x / fig.bbox.width - drag["at"][0],
                              ev.y / fig.bbox.height - drag["at"][1],
                              bb.width, bb.height])
            fig.canvas.draw_idle()

    def _release(ev):
        drag["at"] = None

    fig.canvas.mpl_connect("button_press_event", _press)
    fig.canvas.mpl_connect("motion_notify_event", _move)
    fig.canvas.mpl_connect("button_release_event", _release)

    ax.set_xlabel("Average Normalized FCT ($\\leftarrow$ better)", fontsize=13)
    ax.set_ylabel("Deadlines Miss Rate (%) ($\\downarrow$ better)",
                  fontsize=13)
    ax.tick_params(labelsize=11)
    ax.legend(fontsize=10, frameon=False)
    fig.tight_layout()
    out = os.path.join(HERE, "pareto_srptdl.png")
    fig.savefig(out, dpi=300, bbox_inches="tight")
    fig.savefig(out.replace(".png", ".pdf"), bbox_inches="tight")
    print("wrote %s" % out)
    plt.show()


if __name__ == "__main__":
    main()
