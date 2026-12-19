#!/usr/bin/env python3
"""Generate random per-flow SLO rows for bid_dp.py --mode slo.

Writes slo_targets.csv next to this script, in the format run_slo() parses:

  type 1 (SRPT):     slo_id,1,size_slots,slowdown
  type 2 (deadline): slo_id,2,size_slots,slack,target_q
  type 3 (min-bw):   slo_id,3,size_slots,bandwidth

Feasibility only: every row gets the smallest-w policy that meets its
target (no budgets, no admission control).

Edit the percentages / counts / ranges below; then:

  python3 gen_slo_targets.py [NUM_FLOWS]

NUM_FLOWS (the size of the SLO population) can also be given as the
environment variable SLO_NUM_FLOWS; the experiment runners set it so that
the SLO flows are 15% of all flows (150 of 1000 in the paper's Fig 11).
"""

import os
import random
import sys

# ---------------------------------------------------------------------------
# Edit these
# ---------------------------------------------------------------------------

NUM_FLOWS = int(sys.argv[1]) if len(sys.argv) > 1 else int(os.environ.get("SLO_NUM_FLOWS", "500"))
SEED = 4

# Mix of SLO types. Need not sum to 1; they are normalized.
type_1_percent = 0.30
type_2_percent = 0.35
type_3_percent = 0.35

# Fraction of rows (per type) drawn from the TIGHT ranges below instead of
# the regular ones. The bulk of the population keeps the normal params;
# this small slice gets deliberately demanding SLOs.
TIGHT_FRAC = 0.1

# Type 1 (SRPT / slowdown): size in slots, target slowdown.
# These targets leave little queueing headroom, particularly for short flows.
TYPE_1_SIZE_MIN = 1
TYPE_1_SIZE_MAX = 40
TYPE_1_SLOWDOWN_MIN = 1.5
TYPE_1_SLOWDOWN_MAX = 2.5
TYPE_1_SLOWDOWN_NOISE = 0.03   # +/- around the size-correlated value
# Fraction of type-1 rows that are deliberately SRPT-hostile: a BIG flow
# (upper half of the size range) with a TIGHT slowdown target (bottom of the
# slowdown range). Pure SRPT starves exactly these; a market flow can buy
# its way out, so these rows are where heterogeneous bidding can win.
TYPE_1_INVERT_FRAC = 0.5
# Tight type-1 rows: near-line-rate slowdown on any size.
TYPE_1_TIGHT_SLOWDOWN_MIN = 1.1
TYPE_1_TIGHT_SLOWDOWN_MAX = 1.5

# Type 2 (deadline): size and slack in slots. bid_dp also needs a
# deadline-met probability as the last field. Slack is drawn uniformly,
# independent of size.
TYPE_2_SIZE_MIN = 5
TYPE_2_SIZE_MAX = 60
TYPE_2_SLACK_MIN = 15
TYPE_2_SLACK_MAX = 60
TYPE_2_TARGET_Q = 0.999
# Tight type-2 rows: barely-any-slack deadlines.
TYPE_2_TIGHT_SLACK_MIN = 5
TYPE_2_TIGHT_SLACK_MAX = 15


# Type 3 (min bandwidth): size in slots (kept in the CSV even though
# run_slo() only inverts on the bandwidth target) and fractional bw.  Keep
# these demands moderate; their purpose is to conflict with latency-oriented
# flows, not to reserve most of a link for one flow.
TYPE_3_SIZE_MIN = 15
TYPE_3_SIZE_MAX = 80
TYPE_3_BW_MIN = 0.05
TYPE_3_BW_MAX = 0.15
# Tight type-3 rows: reserve a big slice of the link.
TYPE_3_TIGHT_BW_MIN = 0.1
TYPE_3_TIGHT_BW_MAX = 0.3

OUT_NAME = "slo_targets.csv"

# When 1, run bid_dp.run_slo on the freshly written file so the per-SLO
# strategy tables are inverted and saved in the same run (no separate
# `bid_dp.py --mode slo` pass needed).
DUMP_STRATEGIES = 1

# When 1, targets are not drawn from the ranges above; instead each flow's
# SLO sits just inside its knee: the SLO value at which the inverted w JUMPS
# for a small change in the target (the elbow of the w-vs-SLO curve, not the
# bisection ceiling). Sweeping from loose to tight, the knee is the last SLO
# value before either (a) w grows by more than KNEE_JUMP_RATIO over one grid
# step, or (b) the target stops being attainable at all. The written target
# is that pre-jump value backed off by FEAS_MARGIN (90% of it, on the
# feasible side); the later inversion then picks the smallest w that meets
# it. Sizes are drawn as usual.
SLO_AT_KNEE = 1
FEAS_MARGIN = 0.9
KNEE_Q_SRPT = 0.99      # per-flow P(slowdown <= target) at the knee
KNEE_Q_DL = 0.999       # per-flow P(meet deadline) at the knee
CDF_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "..", "ewma_bid_cdf.txt")

# Jump detector: w multiplying by this factor over one SLO grid step marks
# the wall. The liftoff guards ignore ratio noise while w is still near the
# bisection floor (where a loose target trivially inverts to the minimum w).
KNEE_JUMP_RATIO = 3.0
KNEE_W_LIFT = 1.0        # srpt/deadline: ratio counts only once w > this
KNEE_MINBW_W_LIFT = 10.0 # min-bw scale is different (w in the hundreds)
KNEE_SLACK_MAX = 150     # loosest slack probed
KNEE_SD_MAX = 6.0        # loosest slowdown probed
KNEE_SD_STEP = 0.1
KNEE_BW_STEP = 0.005     # min-bw sweep grid
DL_W_GRID_N = 25         # geometric w grid resolving the deadline w-curve

# ---------------------------------------------------------------------------


def _knee_tables(cdf_path):
    """Load bid_dp, the price env, and the deadline w-grid Q tables.

    The deadline w-curve is resolved once on a geometric w grid: after these
    DL_W_GRID_N solves, w(size, slack) is a pure table lookup and the
    per-size jump scans cost nothing."""
    import sys
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import bid_dp
    import numpy as np
    env = bid_dp.PriceEnv(cdf_path)
    ws = np.geomspace(0.2, bid_dp.DL_W_MAX, DL_W_GRID_N)
    qtabs = []
    for w in ws:
        _, _, ba, _ = bid_dp.deadline_solve(env, float(w))
        Q, _ = bid_dp.deadline_eval(env, ba)
        qtabs.append(Q)
    return env, bid_dp, ws, qtabs


def _knee_slack_jump(bid_dp, ws, qtabs, size, q):
    """Pre-jump slack: sweep slack from loose to tight; the knee is the last
    slack before w(slack) jumps by KNEE_JUMP_RATIO in one step (or the target
    stops being attainable within the w grid)."""
    def w_of(s):
        e = bid_dp.deadline_entry(size, s)
        for i in range(len(ws)):
            if qtabs[i][e] >= q:
                return float(ws[i])
        return None  # unattainable even at the top of the w grid

    prev_w = None
    prev_s = KNEE_SLACK_MAX
    for s in range(KNEE_SLACK_MAX, 0, -1):
        w = w_of(s)
        jumped = (w is None or
                  (prev_w is not None and w > KNEE_JUMP_RATIO * prev_w
                   and w > KNEE_W_LIFT))
        if jumped:
            return prev_s
        prev_w, prev_s = w, s
    return 1  # no jump all the way down: zero-slack is purchasable


def _knee_sd_jump(env, bid_dp, size, q):
    """Pre-jump slowdown: same detector on the slowdown axis, using the real
    SRPT inverter (cheap; solves are memoized)."""
    prev_w = None
    prev_sd = None
    sd = KNEE_SD_MAX
    while sd >= 1.0 - 1e-9:
        w, act = bid_dp.slo_invert_srpt(env, size, float(sd), q)
        jumped = (act < q or
                  (prev_w is not None and w > KNEE_JUMP_RATIO * prev_w
                   and w > KNEE_W_LIFT))
        if jumped:
            return prev_sd if prev_sd is not None else float(sd)
        prev_w, prev_sd = w, float(sd)
        sd = round(sd - KNEE_SD_STEP, 10)
    return prev_sd  # no jump down to line rate


def _knee_bw_jump(env, bid_dp):
    """Pre-jump bandwidth: sweep the target upward; the knee is the last bw
    before w(bw) jumps by KNEE_JUMP_RATIO in one step or the inverter's own
    feasibility test fails."""
    prev_w = None
    prev_bw = None
    bw = KNEE_BW_STEP
    while bw < 1.0:
        bw = round(bw, 3)
        w, _ = bid_dp.slo_invert_minbw(env, bw)
        feasible = _bw_feasible(env, bid_dp, bw)
        jumped = (not feasible or
                  (prev_w is not None and w > KNEE_JUMP_RATIO * prev_w
                   and w > KNEE_MINBW_W_LIFT))
        if jumped:
            return prev_bw if prev_bw is not None else KNEE_BW_STEP
        prev_w, prev_bw = w, bw
        bw += KNEE_BW_STEP
    return prev_bw


def _bw_feasible(env, bid_dp, bw):
    """The inverter's own feasibility test at its returned w."""
    w, _ = bid_dp.slo_invert_minbw(env, bw)
    _, ba = bid_dp.minbw_solve(env, w)
    Q, _ = bid_dp.minbw_eval(env, ba, bw)
    return Q >= 1 - bid_dp.MINBW_FEAS_EPS


def _bw_target(env, bid_dp, bw_knee):
    """The written target: 90% of the knee, then verified as-written (rounded
    to the CSV's 3 decimals). Stepping off the verified knee point can in
    principle flip the grid/fp test, so never trust it unchecked."""
    bw = round(bw_knee * FEAS_MARGIN, 3)
    while bw > 0.001 and not _bw_feasible(env, bid_dp, bw):
        print("knee mode: bw target %.3f fails as written; stepping down" % bw)
        bw = round(bw - 0.001, 3)
    return bw


def _counts(n, percents):
    weights = [max(0.0, p) for p in percents]
    total = sum(weights)
    if total <= 0:
        raise ValueError("at least one type_*_percent must be > 0")
    raw = [p / total * n for p in weights]
    rounded = [int(round(x)) for x in raw]
    # Fix rounding so the counts sum exactly to n.
    drift = n - sum(rounded)
    if drift != 0:
        order = sorted(range(len(rounded)), key=lambda i: raw[i] - rounded[i],
                       reverse=(drift > 0))
        step = 1 if drift > 0 else -1
        for i in order:
            if drift == 0:
                break
            if rounded[i] + step >= 0:
                rounded[i] += step
                drift -= step
    return rounded


def _type1_slowdown(size):
    """Map smaller sizes toward the low end of the slowdown range."""
    if TYPE_1_SIZE_MAX == TYPE_1_SIZE_MIN:
        base = TYPE_1_SLOWDOWN_MIN
    else:
        frac = (size - TYPE_1_SIZE_MIN) / float(TYPE_1_SIZE_MAX - TYPE_1_SIZE_MIN)
        base = TYPE_1_SLOWDOWN_MIN + frac * (TYPE_1_SLOWDOWN_MAX - TYPE_1_SLOWDOWN_MIN)
    noisy = base + random.uniform(-TYPE_1_SLOWDOWN_NOISE, TYPE_1_SLOWDOWN_NOISE)
    return max(TYPE_1_SLOWDOWN_MIN, min(TYPE_1_SLOWDOWN_MAX, noisy))


def main():
    random.seed(SEED)
    n1, n2, n3 = _counts(NUM_FLOWS, [type_1_percent, type_2_percent, type_3_percent])

    n1_tight = int(round(n1 * TIGHT_FRAC))
    n2_tight = int(round(n2 * TIGHT_FRAC))
    n3_tight = int(round(n3 * TIGHT_FRAC))

    if SLO_AT_KNEE:
        print("knee mode: resolving w-vs-SLO curves on %s ..."
              % os.path.basename(CDF_PATH))
        knee_env, knee_dp, knee_ws, knee_qtabs = _knee_tables(CDF_PATH)
        bw_knee = _knee_bw_jump(knee_env, knee_dp)
        bw_tgt = _bw_target(knee_env, knee_dp, bw_knee)
        sd_knee_by_size = {}
        slack_knee_by_size = {}
        print("knee mode: bw jump after %.3f -> target %.3f (margin %.0f%%, verified)"
              % (bw_knee, bw_tgt, 100 * FEAS_MARGIN))

    rows = []
    n1_invert = int(round((n1 - n1_tight) * TYPE_1_INVERT_FRAC))
    for k in range(n1):
        tight = k < n1_tight
        if SLO_AT_KNEE:
            size = random.randint(TYPE_1_SIZE_MIN, TYPE_1_SIZE_MAX)
            if size not in sd_knee_by_size:
                sd_knee_by_size[size] = _knee_sd_jump(knee_env, knee_dp,
                                                      size, KNEE_Q_SRPT)
            # pre-jump slowdown, relaxed 10% into the feasible side
            slowdown = sd_knee_by_size[size] / FEAS_MARGIN
        elif tight:
            # Tight: near-line-rate target, any size.
            size = random.randint(TYPE_1_SIZE_MIN, TYPE_1_SIZE_MAX)
            slowdown = random.uniform(TYPE_1_TIGHT_SLOWDOWN_MIN,
                                      TYPE_1_TIGHT_SLOWDOWN_MAX)
        elif k < n1_tight + n1_invert:
            # SRPT-hostile: big flow, tight slowdown target.
            size = random.randint((TYPE_1_SIZE_MIN + TYPE_1_SIZE_MAX) // 2,
                                  TYPE_1_SIZE_MAX)
            slowdown = TYPE_1_SLOWDOWN_MIN + random.uniform(0, TYPE_1_SLOWDOWN_NOISE)
        else:
            size = random.randint(TYPE_1_SIZE_MIN, TYPE_1_SIZE_MAX)
            slowdown = _type1_slowdown(size)
        rows.append((1, size, slowdown))
    for k in range(n2):
        tight = k < n2_tight
        size = random.randint(TYPE_2_SIZE_MIN, TYPE_2_SIZE_MAX)
        if SLO_AT_KNEE:
            import math
            if size not in slack_knee_by_size:
                slack_knee_by_size[size] = _knee_slack_jump(knee_dp, knee_ws,
                                                            knee_qtabs, size,
                                                            KNEE_Q_DL)
            # pre-jump slack, relaxed 10% into the feasible side
            slack = max(1, int(math.ceil(slack_knee_by_size[size] / FEAS_MARGIN)))
        elif tight:
            slack = random.randint(TYPE_2_TIGHT_SLACK_MIN, TYPE_2_TIGHT_SLACK_MAX)
        else:
            slack = random.randint(TYPE_2_SLACK_MIN, TYPE_2_SLACK_MAX)
        rows.append((2, size, slack, TYPE_2_TARGET_Q))
    for k in range(n3):
        tight = k < n3_tight
        size = random.randint(TYPE_3_SIZE_MIN, TYPE_3_SIZE_MAX)
        if SLO_AT_KNEE:
            bw = bw_tgt
        elif tight:
            bw = random.uniform(TYPE_3_TIGHT_BW_MIN, TYPE_3_TIGHT_BW_MAX)
        else:
            bw = random.uniform(TYPE_3_BW_MIN, TYPE_3_BW_MAX)
        rows.append((3, size, bw))

    random.shuffle(rows)

    out_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), OUT_NAME)
    with open(out_path, "w") as f:
        f.write("# Operator SLO targets. When this file exists, the guild inverts each line to\n")
        f.write("# slo_id, slo_type, state-0, state-1, ...., target\n")
        f.write("# type 1: slo_id,1,size_slots,slowdown\n")
        f.write("# type 2: slo_id,2,size_slots,slack,target_q\n")
        f.write("# type 3: slo_id,3,size_slots,bandwidth\n")
        for slo_id, row in enumerate(rows, start=1):
            cls = row[0]
            if cls == 1:
                f.write("%d,1,%d,%.3f\n" % (slo_id, row[1], row[2]))
            elif cls == 2:
                f.write("%d,2,%d,%d,%.3f\n" % (slo_id, row[1], row[2], row[3]))
            else:
                f.write("%d,3,%d,%.3f\n" % (slo_id, row[1], row[2]))

    print("wrote %d rows to %s  (type1=%d type2=%d type3=%d, "
          "tight=%d+%d+%d)"
          % (len(rows), out_path, n1, n2, n3, n1_tight, n2_tight, n3_tight))

    if DUMP_STRATEGIES:
        if not SLO_AT_KNEE:
            import sys
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import bid_dp as knee_dp
            knee_env = knee_dp.PriceEnv(CDF_PATH)
        print("inverting the %d rows and dumping strategy tables to %s ..."
              % (len(rows), knee_dp.outdir))
        knee_dp.run_slo(knee_env, out_path, min(10, os.cpu_count() or 1))


if __name__ == "__main__":
    main()
