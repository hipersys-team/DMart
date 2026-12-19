#!/usr/bin/env python3
"""Motivating example: three SLO flows fight for one link, slot by slot.

Three flows start simultaneously on a single link (one auction winner per
slot, second-price mechanics irrelevant here -- we only need who wins).

Before simulating, each flow's SLO is inverted with the exact same solvers
the production pipeline uses (bid_dp.py) against the current
ewma_bid_cdf.txt, so the tables here are what the simulator would deploy
for these SLOs:

  type 1 (slowdown SLO) : slo_invert_srpt     -> srpt_solve
  type 2 (deadline SLO) : slo_invert_deadline -> deadline_solve
  type 0 (min-bw SLO)   : slo_invert_minbw    -> minbw_solve

Per-slot state updates mirror the deployed predictors:
  type 1: win -> remaining -= 1
  type 2: win -> remaining -= 1 ; lose -> slack -= 1 ; slack==0 -> aborted
  type 0: win -> remaining -= 1 ; EWMA r <- 0.9 r + 0.1 (win) / 0.9 r (lose)

Ties break toward the smaller flow id, matching the switch comparator.

Edit the flow definitions below, then:
  python3 scripts/motiv_example.py
Writes motiv_example.png next to this script.
"""

import os
import sys

import numpy as np
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bid_dp

# ---------------------------------------------------------------------------
# Edit these: sizes in slots (1 slot = 10 us of link time) and SLO targets
# ---------------------------------------------------------------------------
T1_SIZE = 15                 # slowdown flow
T1_TARGET_SD = 1.06           # slowdown SLO: finish within T1_TARGET_SD * size

T2_SIZE = 10                 # deadline flow
T2_SLACK = 18                # deadline = T2_SIZE + T2_SLACK slots
T2_TARGET_Q = 0.9            # required P(meet deadline) for the inversion

T0_SIZE = 20                 # min-bw flow
T0_TARGET = 0.09             # min EWMA bandwidth share it must hold

MAX_SLOTS = 100              # simulation horizon

CDF_PATH = os.path.join(HERE, "..", "ewma_bid_cdf.txt")

MINBW_BETA = 0.95             # EWMA factor used by the fair predictor


def invert_slos():
    """Run the production SLO inversions and return the three bid tables."""
    env = bid_dp.PriceEnv(CDF_PATH)
    print("price env: avg %.1f, max %.0f" % (env.avg_price, env.max_bid))

    w1, q1 = bid_dp.slo_invert_srpt(env, T1_SIZE, T1_TARGET_SD)
    _, ba1 = bid_dp.srpt_solve(env, w1)
    srpt_table = {k: float(ba1[k]) for k in range(len(ba1))}
    print("type 1: w=%.3f (penalty %.0f), P(slowdown<=%g)=%.3f" %
          (w1, w1 * bid_dp.BASE_PENALTY, T1_TARGET_SD, q1))

    # same 2-slot slack buffer the pipeline applies in _solve_slo_spec
    w2, q2 = bid_dp.slo_invert_deadline(env, T2_SIZE, T2_SLACK - 2, T2_TARGET_Q)
    X, Y, ba2, _ = bid_dp.deadline_solve(env, w2)
    ba2 = np.maximum(ba2, 1)  # legacy post-pass clamp (deadline_save)
    dl_table = {(int(X[i]), int(Y[i])): float(ba2[i]) for i in range(len(X))}
    print("type 2: w=%.3f (reward %.0f), P(meet)=%.3f (target %.2f)" %
          (w2, w2 * bid_dp.BASE_REWARD, q2, T2_TARGET_Q))

    w0, q0 = bid_dp.slo_invert_minbw(env, T0_TARGET)
    _, ba0 = bid_dp.minbw_solve(env, w0)
    print("type 0: w=%.4f, stationary P(r>=%.2f)=%.3f" % (w0, T0_TARGET, q0))

    return srpt_table, dl_table, ba0


class Flow:
    def __init__(self, fid, name, size):
        self.fid = fid
        self.name = name
        self.size = size
        self.remaining = size
        self.done_at = None
        self.aborted_at = None
        self.wins = []           # per-slot outcome while active: 1/0
        self.bids = []           # per-slot bid while active

    @property
    def active(self):
        return self.remaining > 0 and self.aborted_at is None


class SrptFlow(Flow):
    def __init__(self, fid, size, table):
        super().__init__(fid, "slowdown (type 1)", size)
        self.table = table

    def bid(self, t):
        return self.table.get(min(self.remaining, max(self.table)), 1.0)

    def update(self, t, won):
        if won:
            self.remaining -= 1


class DeadlineFlow(Flow):
    def __init__(self, fid, size, slack, table):
        super().__init__(fid, "deadline (type 2)", size)
        self.slack = slack
        self.deadline = size + slack
        self.table = table

    def bid(self, t):
        return self.table.get((self.remaining, self.slack), 1.0)

    def update(self, t, won):
        if won:
            self.remaining -= 1
        else:
            self.slack -= 1
            if self.slack <= 0 and self.remaining > 0:
                self.aborted_at = t + 1


class MinbwFlow(Flow):
    def __init__(self, fid, size, target, table):
        super().__init__(fid, "min-bw (type 0)", size)
        self.target = target
        self.table = table
        # matches m_bw{1.0} in tcp-socket-state.h: starts at full bandwidth
        # and decays under starvation, rather than building up from zero
        self.r = 0.13
        self.r_hist = [self.r]

    def bid(self, t):
        i = min(int(round(self.r * 1000)), len(self.table) - 1)
        return float(self.table[i])

    def update(self, t, won):
        self.r = MINBW_BETA * self.r + (0.1 if won else 0.0)
        self.r_hist.append(self.r)
        if won:
            self.remaining -= 1


def main():
    srpt_table, dl_table, fair_table = invert_slos()
    t1 = SrptFlow(1, T1_SIZE, srpt_table)
    t2 = DeadlineFlow(2, T2_SIZE, T2_SLACK, dl_table)
    t0 = MinbwFlow(3, T0_SIZE, T0_TARGET, fair_table)
    flows = [t1, t2, t0]
    timeline = []            # winning fid per link slot
    # tie-break priority: min-bw beats srpt, srpt beats deadline
    tie_rank = {t0.fid: 2, t1.fid: 1, t2.fid: 0}

    for t in range(MAX_SLOTS):
        live = [f for f in flows if f.active]
        if not live:
            break
        bids = {f.fid: f.bid(t) for f in live}
        # highest bid wins; ties go to the smaller flow id (switch comparator)
        # winner = max(live, key=lambda f: (bids[f.fid], -f.fid))
        # highest bid wins; ties resolved by class priority (see tie_rank)
        winner = max(live, key=lambda f: (bids[f.fid], tie_rank[f.fid]))
        timeline.append(winner.fid)
        for f in live:
            won = f is winner
            f.wins.append(1 if won else 0)
            f.bids.append(bids[f.fid])
            f.update(t, won)
            if f.remaining == 0 and f.done_at is None:
                f.done_at = t + 1

    # ----------------------------- report -----------------------------
    print("slot = 10us of link time; all flows start at slot 0\n")
    for f in flows:
        won = sum(f.wins)
        if f.done_at is not None:
            end = "finished at slot %d" % f.done_at
        elif f.aborted_at is not None:
            end = "ABORTED at slot %d (deadline missed)" % f.aborted_at
        else:
            end = "still running at horizon"
        print("flow %d %-18s size %3d  wins %3d/%3d  %s" %
              (f.fid, f.name, f.size, won, len(f.wins), end))
    if t1.done_at:
        print("  type 1 slowdown = %.2f" % (t1.done_at / float(t1.size)))
    if t2.done_at:
        print("  type 2 deadline %d, finished %d -> %s" %
              (t2.deadline, t2.done_at, "MET" if t2.done_at <= t2.deadline else "MISSED"))
    if t0.r_hist:
        min_r = min(t0.r_hist)
        print("  type 0 min EWMA bw = %.3f (target %.2f) -> %s" %
              (min_r, t0.target, "MET" if min_r >= t0.target else "MISSED"))

    # ------------------------------ plot ------------------------------
    fig, (ax0, ax1, ax2) = plt.subplots(
        3, 1, figsize=(11, 7), sharex=True,
        gridspec_kw={"height_ratios": [1.4, 1.2, 1.0]})

    lanes = [(t1, 2), (t2, 1), (t0, 0)]
    for f, lane in lanes:
        tt = np.arange(len(f.wins))
        w = np.array(f.wins, dtype=bool)
        ax0.scatter(tt[w], np.full(w.sum(), lane), marker="s", s=18,
                    color="tab:green", zorder=3)
        ax0.scatter(tt[~w], np.full((~w).sum(), lane), marker="x", s=14,
                    color="tab:red", alpha=0.6, zorder=2)
        if f.done_at is not None:
            ax0.axvline(f.done_at, color="gray", lw=0.6, ls=":")
            ax0.annotate("f%d done" % f.fid, (f.done_at, lane + 0.18), fontsize=8)
        if f.aborted_at is not None:
            ax0.annotate("f%d aborted" % f.fid, (f.aborted_at, lane + 0.18),
                         fontsize=8, color="red")
    if t2.done_at or t2.aborted_at:
        ax0.axvline(t2.deadline, color="tab:orange", lw=1.2, ls="--")
        ax0.annotate("deadline", (t2.deadline, 2.35), color="tab:orange", fontsize=8)
    ax0.set_yticks([2, 1, 0])
    ax0.set_yticklabels(["type 1\n(slowdown)", "type 2\n(deadline)", "type 0\n(min-bw)"])
    ax0.set_ylim(-0.5, 2.7)
    ax0.set_title("Per-slot auction outcome (green = win, red x = lose)")

    for f, _ in lanes:
        ax1.step(np.arange(len(f.bids)), f.bids, where="post",
                 label="f%d %s" % (f.fid, f.name))
    ax1.set_ylabel("bid")
    ax1.legend(fontsize=8, loc="best")
    ax1.set_title("Bids per slot")

    ax2.step(np.arange(len(t0.r_hist)), t0.r_hist, where="post", color="tab:blue")
    ax2.axhline(t0.target, color="tab:orange", ls="--", lw=1)
    ax2.set_ylabel("EWMA bw")
    ax2.set_xlabel("auction slot (10 us each)")
    ax2.set_title("Min-bw flow: EWMA bandwidth vs target")

    fig.tight_layout()
    out = os.path.join(HERE, "motiv_example.png")
    fig.savefig(out, dpi=300)
    print("\nwrote %s" % out)

    # ------------------- paper-style link timeline strip -------------------
    # Mimics the motivation figure: one black-outlined bar per link, colored
    # squares for owned slots (white separators), a few trailing empty slots,
    # a "(x) name" caption under the bar, and a boxed SLO-status row with the
    # flow labels below the boxes. No axes or ticks, like the original.
    colors = {t1.fid: "#FFC000",     # F1 slowdown: yellow
              t2.fid: "#1F4E5F",     # F2 deadline: dark blue
              t0.fid: "#5BC8F5"}     # F3 min-bw:  light blue
    labels = {t1.fid: "F$_1$",
              t2.fid: "F$_2$",
              t0.fid: "F$_3$"}

    met = {
        t1.fid: t1.done_at is not None and t1.done_at <= 1.1*T1_TARGET_SD * t1.size,
        t2.fid: t2.done_at is not None and t2.done_at <= t2.deadline,
        t0.fid: bool(t0.r_hist) and min(t0.r_hist) >= t0.target,
    }

    n = len(timeline)
    pad = max(2, int(round(0.08 * n)))   # trailing empty slots, as in the figure
    total = n + pad

    fig2, axs = plt.subplots(1, 2, figsize=(12, 2.4),
                             gridspec_kw={"width_ratios": [8.5, 1.3],
                                          "wspace": 0.06})
    axt, axst = axs

    # colored slot squares with thin white separators
    for i, fid in enumerate(timeline):
        axt.add_patch(plt.Rectangle((i, 0), 1, 1, facecolor=colors[fid],
                                    edgecolor="white", linewidth=1.4))
    # 5 of these slots = one slot of the reference diagram: mark every 5th
    # boundary with a slightly thicker black line
    for x in range(5, total, 5):
        axt.plot([x, x], [0, 1], color="black", lw=2.2, solid_capstyle="butt")
    # black outline around the whole bar (including the empty tail)
    axt.add_patch(plt.Rectangle((0, 0), total, 1, fill=False,
                                edgecolor="black", linewidth=1.6))
    if t2.done_at or t2.aborted_at:
        axt.plot([t2.deadline, t2.deadline], [0, 1.18], color="black",
                 lw=1.4, ls=(0, (4, 2)), clip_on=False)
        axt.text(t2.deadline, 1.28, "F$_2$ deadline", ha="center",
                 va="bottom", fontsize=15)
    axt.set_xlim(-0.5, total + 0.5)
    axt.set_ylim(-1.15, 1.6)
    axt.set_xticks([])
    axt.set_yticks([])
    axt.axis("off")
    handles = [plt.Rectangle((0, 0), 1, 1, facecolor=colors[fid],
                             edgecolor="black", linewidth=0.6)
               for fid in (t1.fid, t2.fid, t0.fid)]
    # flow labels directly under the timeline bar (bar bottom is y=0, i.e.
    # axes fraction 0.418 of the ylim span)
    axt.legend(handles, [labels[fid] for fid in (t1.fid, t2.fid, t0.fid)],
               loc="upper center", bbox_to_anchor=(0.5, 0.40),
               ncol=3, fontsize=16, frameon=False,
               handlelength=1.0, handleheight=1.0, columnspacing=1.4)

    # SLO status: boxed check/cross row aligned in height with the timeline
    # bar (y 0..1 in shared data coordinates), flow labels underneath
    axst.text(1.5, 1.28, "SLO status", ha="center", va="bottom", fontsize=15)
    for j, (fid, name) in enumerate([(t1.fid, "F$_1$"),
                                     (t2.fid, "F$_2$"),
                                     (t0.fid, "F$_3$")]):
        ok = met[fid]
        axst.add_patch(plt.Rectangle((j, 0), 1, 1, facecolor="white",
                                     edgecolor="black", linewidth=1.4))
        axst.text(j + 0.5, 0.5, u"\u2713" if ok else u"\u2717",
                  ha="center", va="center", fontsize=20,
                  color="#1e9e3e" if ok else "#e02020", fontweight="bold")
        axst.text(j + 0.5, -0.38, name, ha="center", va="center", fontsize=14)
    axst.set_xlim(-0.2, 3.2)
    axst.set_ylim(-1.15, 1.6)
    axst.axis("off")

    out2 = os.path.join(HERE, "motiv_example_timeline.png")
    fig2.savefig(out2, dpi=300, bbox_inches="tight")
    print("wrote %s" % out2)

    # ----------------------- standalone bid-vs-time plot -----------------------
    # Bids on top; a thin ownership band (winner per slot) under the same
    # x-axis. Per-slot background shading in the winner's color makes the
    # handoffs visible right where the bid lines cross.
    fig3, (axb, axw) = plt.subplots(
        2, 1, figsize=(9, 3.4), sharex=True,
        gridspec_kw={"height_ratios": [6, 1.4], "hspace": 0.08})
    bid_names = {t1.fid: "F$_1$ (latency)",
                 t2.fid: "F$_2$ (deadline)",
                 t0.fid: "F$_3$ (min-bw)"}
    for i, fid in enumerate(timeline):
        axb.axvspan(i, i + 1, facecolor=colors[fid], alpha=0.13, lw=0)
        axw.add_patch(plt.Rectangle((i, 0), 1, 1, facecolor=colors[fid],
                                    edgecolor="white", linewidth=0.8))
    for f in (t1, t2, t0):
        axb.step(np.arange(len(f.bids) + 1),
                 list(f.bids) + [f.bids[-1]], where="post",
                 color=colors[f.fid], lw=2.5, label=bid_names[f.fid])
    axb.set_ylabel("Bid ($)", fontsize=16)
    axb.tick_params(labelsize=14)
    axb.legend(fontsize=14, loc="lower center", bbox_to_anchor=(0.5, 1.01),
               ncol=3, frameon=False, columnspacing=1.6, handlelength=1.6)
    axb.set_xlim(0, len(timeline))

    # SLO status boxes, top right of the bid panel
    axss = axb.inset_axes([0.80, 0.55, 0.17, 0.34])
    axss.text(1.5, 1.55, "SLO status", ha="center", va="bottom", fontsize=12)
    for j, (fid, nm) in enumerate([(t1.fid, "F$_1$"),
                                   (t2.fid, "F$_2$"),
                                   (t0.fid, "F$_3$")]):
        ok = met[fid]
        axss.add_patch(plt.Rectangle((j, 0), 1, 1, facecolor="white",
                                     edgecolor="black", linewidth=1.4))
        axss.text(j + 0.5, 0.5, u"\u2713" if ok else u"\u2717",
                  ha="center", va="center", fontsize=15,
                  color="#1e9e3e" if ok else "#e02020", fontweight="bold")
        axss.text(j + 0.5, -0.55, nm, ha="center", va="center", fontsize=11)
    axss.set_xlim(-0.1, 3.1)
    axss.set_ylim(-1.1, 2.0)
    axss.axis("off")

    # 5-slot boundaries, as in the standalone timeline strip
    for x in range(5, len(timeline), 5):
        axw.plot([x, x], [0, 1], color="black", lw=2.2, solid_capstyle="butt")
    axw.add_patch(plt.Rectangle((0, 0), len(timeline), 1, fill=False,
                                edgecolor="black", linewidth=1.2))
    # F2 deadline marker on the winner band
    if t2.done_at or t2.aborted_at:
        axw.plot([t2.deadline, t2.deadline], [0, 1.65], color="black",
                 lw=1.6, ls=(0, (4, 2)), clip_on=False, zorder=5)
        axw.text(t2.deadline, 1.85, "F$_2$ deadline", ha="center",
                 va="bottom", fontsize=11, clip_on=False)
    axw.set_ylim(0, 1)
    axw.set_yticks([])
    axw.set_ylabel("Winner ", fontsize=12, rotation=0, ha="right", va="center")
    axw.set_xlabel("Auction slot (RTT)", fontsize=16)
    axw.tick_params(labelsize=14)

    fig3.tight_layout()
    out3 = os.path.join(HERE, "motiv_example_bids.png")
    fig3.savefig(out3, dpi=300, bbox_inches="tight")
    fig3.savefig(os.path.splitext(out3)[0] + ".pdf", bbox_inches="tight")
    print("wrote %s" % out3)
    plt.show()


if __name__ == "__main__":
    main()
