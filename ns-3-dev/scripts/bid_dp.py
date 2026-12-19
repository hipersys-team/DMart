"""Fit DMart's bidding policy tables from the global price CDF (ewma_bid_cdf.txt).

Three flow classes are solved as dynamic programs over the price distribution:
deadline (remaining size x remaining slack -> bid), SRPT (remaining size -> bid,
flat per-round penalty) and min-bandwidth (achieved share -> bid, reservation
price). For each the script can also evaluate the exact SLO-attainment
probability Q(w) and expected spend C(w) of a policy and invert a target to a
weight w (used by --mode slo / group_slo, see docs/BIDDING_POLICIES.md).

Usage:
  python3 bid_dp.py --mode default [--cdf ewma_bid_cdf.txt] [--outdir src/internet/model]
      writes dl_bid_strategy_0.csv, srpt_bid_strategy_0.csv, fair_bid_strategy_0.csv
      with the default weights (SRPT 360, deadline 90000, min-bandwidth 10%)
  python3 bid_dp.py --mode slo --spec scripts/slo_targets.csv
      one table set per SLO id, weights inverted from the targets
  python3 bid_dp.py --mode group_slo --group-spec scripts/group_slo_targets.csv

The runners call --mode default after every round (experiments/lib/common.sh).
Note: this solver descends from the older RL_deadline.py / RL_srpt.py /
RL_fairness.py scripts but is not numerically identical to them; the SRPT
model in particular uses a flat penalty where RL_srpt.py used a size-shaped
one, so tables fitted here differ from those of the paper's early runs.
"""

import argparse
from concurrent.futures import ProcessPoolExecutor, as_completed
import os
import sys

# One BLAS thread per worker. Otherwise N processes each spawn a full
# OpenBLAS/MKL pool and they thrash the same cores.
for _thread_var in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS",
                    "MKL_NUM_THREADS", "NUMEXPR_NUM_THREADS"):
    os.environ.setdefault(_thread_var, "1")

import numpy as np
import os as _os
import matplotlib
# headless by default: the figures below are debugging aids (debug=1); set MPLBACKEND to
# an interactive backend to look at them
matplotlib.use(_os.environ.get('MPLBACKEND', 'Agg'))
import matplotlib.pyplot as plt
from collections import OrderedDict

# Per-process memo caches (speed only; results are the exact arrays the
# uncached call would return). The SLO bisections walk the same fixed w
# grid for every row, so solves repeat heavily both within one inversion
# and across rows handled by the same worker. Keyed by id(env): each
# worker process holds a single PriceEnv for its lifetime.
_dl_solve_cache = OrderedDict()
_dl_eval_cache = OrderedDict()
_mbw_solve_cache = OrderedDict()
_mbw_eval_cache = OrderedDict()
_mbw_invert_cache = OrderedDict()


def _memo_get(cache, key):
    hit = cache.get(key)
    if hit is not None:
        cache.move_to_end(key)
    return hit


def _memo_put(cache, key, val, cap):
    cache[key] = val
    if len(cache) > cap:
        cache.popitem(last=False)
    return val


w_dl = 0.75
w_srpt = 1.2
w_minbw = 1.0
minbw = 0.20   # link share the min-bandwidth table aims for; the paper's runs aimed at 0.2 to hold a 10% target with margin
debug = 0
# Repo-relative defaults (this file lives in <ns-3 root>/scripts/).
_NS3_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Policy tables are read by ns-3 relative to the process cwd (src/internet/model/...),
# so prefer a cwd-local table directory (experiment job dirs) over the repo copy.
outdir = (os.path.join(os.getcwd(), "src", "internet", "model")
          if os.path.isdir(os.path.join(os.getcwd(), "src", "internet", "model"))
          else os.path.join(_NS3_ROOT, "src", "internet", "model"))
_slo_worker_env = None

# ---------------------------------------------------------------------------
# Price environment (identical CDF processing to the three legacy scripts)
# ---------------------------------------------------------------------------

class PriceEnv:
    def __init__(self, path="ewma_bid_cdf.txt"):
        cdf_b, cdf_F = [], []
        avg = 0.0
        cdfp = 0.0
        with open(path, "r") as f:
            for line in f:
                bid = float(line.split(',')[0])
                cdf = float(line.split(',')[1])
                cdf_b.append(bid)
                cdf_F.append(cdf)
                avg = avg + (cdf - cdfp) * bid
                cdfp = cdf

        self.cdf_b = np.array(cdf_b)
        inclusive_F = np.array(cdf_F)

        # The empirical file stores G(b) = P(price <= b), but the auction
        # admits a flow only when price < bid.  Therefore an action at grid
        # index k wins with G[k-1], not G[k].  Keep the standard inclusive CDF
        # on disk and convert it once here for every policy solver.
        win_F = np.zeros_like(inclusive_F)
        win_F[1:] = inclusive_F[:-1]

        # E[price | price < bid].  The numerator is the cumulative price mass
        # strictly below each bid and must use the same strict denominator.
        mass = np.diff(np.insert(inclusive_F, 0, 0.0))
        cumulative_cost = np.cumsum(mass * self.cdf_b)
        strict_cost = np.zeros_like(cumulative_cost)
        strict_cost[1:] = cumulative_cost[:-1]
        exp_bid = np.divide(strict_cost,
                            win_F,
                            out=np.zeros_like(strict_cost),
                            where=win_F > 0)

        self.cdf_F = win_F
        self.exp_bid = exp_bid
        self.avg_price = avg
        self.max_bid = max(cdf_b)
        # integral of the CDF, used by the SRPT closed form (legacy cdf_int)
        self.cdf_int = np.array(
            [np.trapz(self.cdf_F[:k + 1], dx=1) for k in range(len(self.cdf_F))])


# ---------------------------------------------------------------------------
# Deadline flows: exact port of the RL_deadline.py value iteration
# ---------------------------------------------------------------------------

DL_MAX_FCT = 200
DL_MAX_DL = 200
DL_P = 0.95     # prob. a win does not consume slack
DL_GAMMA = 1.0
DL_BONUS = 1
BASE_REWARD = 120000

# Ceiling of the w bisection in slo_invert_deadline.
DL_W_MAX = 10.0

def deadline_solve(env, w):
    """Pass 1. Returns (X, Y, best_action, Vs); best_action holds bid values.

    Canonical deadline DP (single source of truth; RL_deadline.py mirrors
    this). Terminal reward uses an additive bonus capped at 15% of reward for
    early completion (re = 0.15 * reward), rewarding finishing ahead of
    schedule and keeping the policy aggressive throughout.
    """
    _mkey = (id(env), float(w))
    _hit = _memo_get(_dl_solve_cache, _mkey)
    if _hit is not None:
        return _hit
    reward = BASE_REWARD*w
    re = reward*0.15
    x_vector = np.arange(0, DL_MAX_FCT + 1, 1)
    y_vector = np.arange(0, DL_MAX_DL + 1, 1)
    X = np.repeat(x_vector, len(y_vector))
    Y = np.tile(y_vector, len(x_vector))
    num_states = len(X)

    Vs = np.where(X == 0, float(reward), 0.0)
    best_action = np.zeros(num_states)

    F = env.cdf_F
    E = env.exp_bid
    # Bid cap: the max observed price (where the empirical CDF tops out).
    # This is the bid to beat to win; bids never exceed it.
    max_bid = float(env.cdf_b[int(np.argmax(F >= F[-1]))])

    # Algebraically identical regrouping of the legacy y1+y2+y3 (values agree
    # to float rounding): y = F*(B-E) + F*gamma*(p*Vw + (1-p)*Vw2)
    #                       + (1-F)*gamma*Vlose
    # The first term and (1-F) are state-independent, so they are hoisted and
    # the per-state work is two fused multiply-adds into a reused buffer
    # instead of ~8 temporaries plus a Python-level max().
    FBE = F * (DL_BONUS - E)
    ONE_MINUS_F = 1.0 - F
    buf = np.empty_like(F)
    buf2 = np.empty_like(F)
    stride = DL_MAX_DL + 1
    for iy in range(num_states):
        if X[iy] == 0:
            if Y[iy] >= 1:
                # Flat base (any on-time finish earns the full reward, so the
                # marginal-value ordering at tight slack stays correct) plus a
                # 15% early-finish bonus so young flows bid seriously from
                # their first round instead of deferring until slack burns.
                Vs[iy] = reward + min(re, Y[iy] * re / 6)
                #Vs[iy] = reward
            else:
                Vs[iy] = 0
                best_action[iy] = 0
        elif Y[iy] == 0:
            Vs[iy] = 0
            best_action[iy] = 0
        else:
            win_v = DL_GAMMA * (DL_P * Vs[iy - stride]
                                + (1 - DL_P) * Vs[iy - stride - 1])
            lose_v = DL_GAMMA * Vs[iy - 1]
            np.multiply(F, win_v, out=buf)
            buf += FBE
            np.multiply(ONE_MINUS_F, lose_v, out=buf2)
            buf += buf2
            Vs[iy] = buf.max()
            # Policy: bid the marginal value of winning this slot (the exact
            # second-price optimum), capped at the max observed price.
            v_win = DL_BONUS + win_v
            best_action[iy] = min(max(v_win - lose_v, 0.0), max_bid)

    return _memo_put(_dl_solve_cache, _mkey, (X, Y, best_action, Vs), 40)


def deadline_eval(env, best_action):
    """Passes 2+3. Same sweep/indexing as pass 1, max replaced by the frozen
    policy. Returns (Q, C): per-state deadline-met probability and expected
    total spend. Uses the deployed policy, i.e. index max(1, argmax) exactly
    as written to the strategy CSV."""
    _mkey = (id(env), id(best_action))
    _hit = _memo_get(_dl_eval_cache, _mkey)
    if _hit is not None and _hit[0] is best_action:
        return _hit[1], _hit[2]
    x_vector = np.arange(0, DL_MAX_FCT + 1, 1)
    y_vector = np.arange(0, DL_MAX_DL + 1, 1)
    X = np.repeat(x_vector, len(y_vector))
    Y = np.tile(y_vector, len(x_vector))
    num_states = len(X)

    Q = np.zeros(num_states)
    C = np.zeros(num_states)
    for iy in range(num_states):
        if X[iy] == 0:
            if (Y[iy] >= 1):
              Q[iy] = 1.0
            else:
              Q[iy] = 0
        elif Y[iy] == 0:
            Q[iy] = 0
            C[iy] = 0
        else:
            # Tie-break bids may sit above the grid top; they carry the
            # terminal plateau's win probability and expected payment.
            # (searchsorted == first index with cdf_b >= bid, same as the
            # legacy np.where scan, without materializing the mask.)
            i = int(np.searchsorted(env.cdf_b, best_action[iy], side='left'))
            if i >= len(env.cdf_b):
                i = len(env.cdf_b) - 1
            F = env.cdf_F[i]
            E = env.exp_bid[i]
            stride = DL_MAX_DL + 1
            win_q = DL_P * Q[iy - stride] + (1 - DL_P) * Q[iy - stride - 1]
            win_c = DL_P * C[iy - stride] + (1 - DL_P) * C[iy - stride - 1]
            Q[iy] = F * win_q + (1 - F) * Q[iy - 1]
            C[iy] = F * (E + win_c) + (1 - F) * C[iy - 1]
    _memo_put(_dl_eval_cache, _mkey, (best_action, Q, C), 40)
    return Q, C


def deadline_save(idd, X, Y, best_action):
    ba = np.maximum(best_action, 1)  # legacy post-pass clamp
    data = np.column_stack((X, Y, ba))
    outfile = os.path.join(outdir, "dl_bid_strategy_{}.csv".format(idd))
    np.savetxt(outfile, data, delimiter=',', fmt='%.0f', comments='')


def deadline_entry(size, slack):
    return int(size * (DL_MAX_DL + 1) + slack)


# ---------------------------------------------------------------------------
# SRPT flows: closed form (the use_rl=0 / ba2 branch of RL_srpt.py)
# ---------------------------------------------------------------------------

SRPT_MAX_FCT = 500
SRPT_EPS_LEGACY = 0.9  # legacy size-shaping strength (RL_srpt.py epsilon)
BASE_PENALTY = 300
SRPT_TARGET_Q = 0.99

def srpt_bid_index(env, stall_pen):
    """Optimal bid for per-slot stall penalty c: first bid with
    integral_0^b F(x) dx >= c (exact argmax of the renewal Bellman)."""
    i = int(np.searchsorted(env.cdf_int, stall_pen, side='left'))
    if i >= len(env.cdf_b):
        return len(env.cdf_b) - 1  # penalty beyond price support: bid the max
    return i


def srpt_solve(env, w, shaped=True):
    """Pass 1. Flat penalty (default): c = w for every state -> constant bid.
    shaped=True reproduces the legacy size-shaped penalty
    c(s) = w*(1 - 0.9*s/max_fct) for regression against RL_srpt.py."""
    X = np.arange(0, SRPT_MAX_FCT + 1, 1)
    ba2 = np.zeros(len(X))
    for k in range(len(X)):
        c = w * BASE_PENALTY * (1 - SRPT_EPS_LEGACY * X[k] / SRPT_MAX_FCT) if shaped else w
        ba2[k] = env.cdf_b[srpt_bid_index(env, c)]
    return X, ba2


def srpt_eval(env, best_action):
    """Passes 2+3 in closed form, w - is the index of best bid"""
    X = np.arange(0, SRPT_MAX_FCT + 1, 1)
    num_states = len(X)

    Q = np.zeros(num_states)
    C = np.zeros(num_states)

    for k in range(len(X)):
      ii = np.where(env.cdf_b >= best_action[k])[0]
      i = ii[0]
      F = env.cdf_F[i]
      E = env.exp_bid[i]
      if X[k] == 0:
        Q[k] = 0
        C[k] = 0
      else:
        Q[k] = Q[k-1] + 1/F
        C[k] = F*(C[k-1] + E)

    return Q, C 


def srpt_meet_probability(env, best_action, size, target_slowdown):
    """Probability that a flow meets its slowdown target under a frozen policy.

    One auction slot elapses on every transition. A win completes one unit of
    remaining flow size; a loss leaves the remaining size unchanged.
    """
    size = int(size)
    max_slots = int(np.floor(size * target_slowdown + 1e-12))
    if size <= 0:
        return 1.0
    if max_slots < size:
        return 0.0

    # previous[k] is P(finish k remaining units within t - 1 slots).
    previous = np.zeros(size + 1)
    previous[0] = 1.0

    win_probability = np.zeros(size + 1)
    for k in range(1, size + 1):
        bid_index = np.searchsorted(env.cdf_b, best_action[k], side='left')
        bid_index = min(bid_index, len(env.cdf_b) - 1)
        win_probability[k] = env.cdf_F[bid_index]

    for _ in range(1, max_slots + 1):
        current = np.zeros(size + 1)
        current[0] = 1.0
        for k in range(1, size + 1):
            p_win = win_probability[k]
            current[k] = (
                p_win * previous[k - 1]
                + (1.0 - p_win) * previous[k]
            )
        previous = current

    return previous[size]


def srpt_save(idd, X, ba2):
    data = np.column_stack((X, ba2))
    outfile = os.path.join(outdir, "srpt_bid_strategy_{}.csv".format(idd))
    np.savetxt(outfile, data, delimiter=',', fmt='%.1f', comments='')


# ---------------------------------------------------------------------------
# Min-bandwidth flows: reservation-price policy
# ---------------------------------------------------------------------------
# TODO : Fix this shit soon
MINBW_STEP = 0.001
MINBW_BETA = 0.9
MINBW_GAMMA = 1
MINBW_EPS = 0.001
# Feasibility tolerance for the min-bw attainment test. Q sums the stationary
# distribution's mass at/above the target; fp rounding leaves O(1e-14) of
# phantom tail mass depending on the price CDF's numerics, so a strict
# Q >= 1 flips arbitrarily between CDFs and pins w at the doubling ceiling.
MINBW_FEAS_EPS = 1e-9
tol=1e-8
max_iter=1000

#def minbw_rewards(r, w):
#    """
#    Marginal rewards obtained from derivative of capped log utility:
#    """
#    beta=MINBW_BETA
#    eps=MINBW_EPS
#    r_win  = beta * r + (1.0 - beta)
#    r_lose = beta * r
#
#    dU = w / (r + eps)
#    R_win  = dU * (r_win  - r)
#    R_lose = dU * (r_lose - r)
#    return R_win, R_lose, r_win, r_lose

def minbw_rewards(r, w):
    beta = MINBW_BETA
    eps=MINBW_EPS
    r_win  = beta * r + (1.0 - beta)
    r_lose = beta * r

    R_win  = w * np.log(r_win  + eps)
    R_lose = w * np.log(r_lose + eps)

    return R_win, R_lose, r_win, r_lose



def minbw_state_index(r, R):
    """Nearest EWMA-state index."""
    i = int(round(r / MINBW_STEP))
    return max(0, min(i, len(R) - 1))


def minbw_solve(env, w):
    _mkey = (id(env), float(w))
    _hit = _memo_get(_mbw_solve_cache, _mkey)
    if _hit is not None:
        return _hit
    R = np.arange(0.0, 1.0 + MINBW_STEP, MINBW_STEP)
    n = len(R)

    V = np.zeros(n)
    best_action = np.zeros(n)

    beta = MINBW_BETA
    eps = MINBW_EPS

    # State-independent pieces, hoisted out of the value iteration. Computed
    # per scalar exactly as the old inner loop did (vectorized np.log can
    # round differently from the scalar path), so the doubles are identical.
    R_win_v = np.empty(n)
    R_lose_v = np.empty(n)
    iw = np.empty(n, dtype=int)
    il = np.empty(n, dtype=int)
    for k, r in enumerate(R):
        R_win_v[k], R_lose_v[k], r_w, r_l = minbw_rewards(r, w)
        iw[k] = minbw_state_index(r_w, R)
        il[k] = minbw_state_index(r_l, R)

    Fg = env.cdf_F
    Eg = env.exp_bid
    # per-iteration work buffer: q[k, i] = F_i * (v_k - E_i), the same
    # elementwise expression the old inner loop computed one state at a time
    qbuf = np.empty((n, len(Fg)))

    for it in range(max_iter):
        v = (R_win_v - R_lose_v) + (V[iw] - V[il])

        np.subtract(v[:, None], Eg[None, :], out=qbuf)
        np.multiply(qbuf, Fg[None, :], out=qbuf)
        a = qbuf.argmax(axis=1)

        new_action = env.cdf_b[a]

        # Full Bellman value
        Fa = Fg[a]
        Ea = Eg[a]
        V_new = (
            Fa * (R_win_v - Ea + V[iw])
            + (1.0 - Fa) * (R_lose_v + V[il])
        )

        # Relative value iteration since gamma = 1
        V_new -= V_new[-1]

        diff = np.max(np.abs(V_new - V))

        V = V_new
        best_action = new_action

        if diff < tol:
            break

    return _memo_put(_mbw_solve_cache, _mkey, (R, best_action), 64)

def minbw_eval(env, best_action, target_bw, return_wr=False):
    _mkey = (id(env), id(best_action), float(target_bw))
    _hit = _memo_get(_mbw_eval_cache, _mkey)
    if _hit is not None and _hit[0] is best_action:
        return (_hit[1], _hit[2], _hit[3]) if return_wr else (_hit[1], _hit[2])

    R = np.arange(0.0, 1.0 + MINBW_STEP, MINBW_STEP)
    n = len(R)
    Fp = np.zeros(n)
    Ep = np.zeros(n)
    beta=MINBW_BETA

    P = np.zeros((n, n))
    for k, r in enumerate(R):
        i = np.searchsorted(env.cdf_b, best_action[k], side='left')
        i = min(i, len(env.cdf_b) - 1)

        Fp[k] = env.cdf_F[i]
        Ep[k] = env.exp_bid[i]

        iw = minbw_state_index(beta*r + (1-beta), R)
        il = minbw_state_index(beta*r, R)

        P[k, iw] += Fp[k]
        P[k, il] += 1 - Fp[k]

    #pi = np.ones(n) / n
    pi = np.zeros(n)
    pi[minbw_state_index(1.0, R)] = 1.0
    for _ in range(max_iter):
        pi2 = pi @ P
        if np.max(np.abs(pi2 - pi)) < tol:
            pi = pi2
            break
        pi = pi2

    #Q = np.sum(pi * R)              # avg bandwidth
    #C = np.sum(pi * Fp * Ep)        # avg cost/round
    Q = np.sum(pi[R >= target_bw])
    C = np.sum(pi * Fp * Ep)

    wr = float(np.sum(pi * Fp))
    _memo_put(_mbw_eval_cache, _mkey, (best_action, Q, C, wr), 64)
    if return_wr:
        return Q, C, wr
    return Q, C

def minbw_save(idd, ba):
    R = np.arange(0.0, 1.0 + MINBW_STEP, MINBW_STEP)
    data = np.column_stack((R, ba))
    outfile = os.path.join(outdir, "fair_bid_strategy_{}.csv".format(idd))
    np.savetxt(outfile, data, delimiter=',', fmt='%.3f', comments='')


# ---------------------------------------------------------------------------
# Operator SLOs -> rewards (guild inversion)
# ---------------------------------------------------------------------------

SLO_BYTES_PER_SLOT = 62500.0  # 10us slot at 50Gbps access links


def bytes_to_slots(nbytes):
    return max(1, int(np.ceil(float(nbytes) / SLO_BYTES_PER_SLOT)))



def group_slo_invert_srpt(env, n_lo, n_hi, target_sd):
    """Smallest w with E[slowdown] <= target for the binding size n_hi.
    Returns (w, attainable)."""
    # scale at which even the most-shaped state in range bids the grid top:
    # beyond this, larger w cannot change the schedule inside the range
    wmin = 0.1
    wmax = 10
    for _ in range(15):
      mid = 0.5*(wmin + wmax)
      x, ba = srpt_solve(env, mid)
      Q, C = srpt_eval(env, ba)
      Q_avg = 0
      m = 0
      for k in range(n_lo, n_hi):
        Q_avg += Q[k]/k
        m += 1
      Q_avg = Q_avg/m

      #print("SRPT invert : mid - {}, Qavg - {}, target - {}".format(mid, Q_avg, target_sd))
      if Q_avg <= target_sd:
        wmax = mid
      else:
        wmin = mid
    return wmax, Q_avg



def slo_invert_srpt(env, n_hi, target_sd, target_q=SRPT_TARGET_Q):
    """Smallest w that meets the slowdown target with probability target_q.

    Returns (w, attainable_probability).
    """
    # scale at which even the most-shaped state in range bids the grid top:
    # beyond this, larger w cannot change the schedule inside the range
    wmin = 0.1
    wmax = 10
    for _ in range(15):
      mid = 0.5*(wmin + wmax)
      x, ba = srpt_solve(env, mid)
      meet_q = srpt_meet_probability(env, ba, n_hi, target_sd)
      #print("SRPT invert : mid - {}, P(meet) - {}, target Q - {}".format(mid, meet_q, target_q))
      if meet_q >= target_q:
        wmax = mid
      else:
        wmin = mid

    # Report attainment for the policy actually returned, rather than for the
    # final midpoint (which may be on the other side of a policy jump).
    x, ba = srpt_solve(env, wmax)
    meet_q = srpt_meet_probability(env, ba, n_hi, target_sd)
    return wmax, meet_q



def group_slo_invert_deadline(env, n_lo, n_hi, slack_lo, slack_hi, target_q):
    """Smallest w with P(meet) >= target_q at the binding state
    (n_hi slots, min_slack). Returns (w, attainable). Uses the same
    deadline_solve that fits the deployed table, so the inversion is exact."""
    wmin = 0.2
    wmax = 10

    for _ in range(15):
      mid = 0.5*(wmin + wmax)
      x, y, ba, vs = deadline_solve(env, mid)
      Q, C = deadline_eval(env, ba)
      Q_avg = 0
      m = 0
      for i in range(n_lo, n_hi):
        for j in range(slack_lo, slack_hi):
          Q_avg += Q[deadline_entry(i, j)]
          m += 1
      Q_avg = Q_avg/m
      #print("Deadline invert : mid - {}, Qavg - {}, target - {}".format(mid, Q_avg, target_q))
      if Q_avg >= target_q:
        wmax = mid
      else:
        wmin = mid

    return wmax, Q_avg

def slo_invert_deadline(env, n_hi, min_slack, target_q):
    """Smallest w with P(meet) >= target_q at the binding state
    (n_hi slots, min_slack). Returns (w, attainable). Uses the same
    deadline_solve that fits the deployed table, so the inversion is exact."""
    wmin = 0.2
    wmax = DL_W_MAX

    for _ in range(15):
      mid = 0.5*(wmin + wmax)
      x, y, ba, vs = deadline_solve(env, mid)
      Q, C = deadline_eval(env, ba)
      #print("Deadline invert : mid - {}, Q - {}, target - {}".format(mid, Q[deadline_entry(n_hi, min_slack)], target_q))
      if Q[deadline_entry(n_hi, min_slack)] >= target_q:
        wmax = mid
      else:
        wmin = mid

    return wmax, Q[deadline_entry(n_hi, min_slack)]


def slo_invert_minbw(env, target_bw):
    """Smallest w with long term average min_bw = targte_bw """
    _mkey = (id(env), float(target_bw))
    _hit = _memo_get(_mbw_invert_cache, _mkey)
    if _hit is not None:
        return _hit
    wmin = 0.0005
    wmax = 10
    for _ in range(15):
      R, ba = minbw_solve(env, wmax)
      Q, C = minbw_eval(env, ba, target_bw)
      if Q < 1 - MINBW_FEAS_EPS:
        wmin = wmax
        wmax = 2*wmax
      else:
        break

    for _ in range(15):
      mid = 0.5*(wmin + wmax)
      R, ba= minbw_solve(env, mid)
      Q, C = minbw_eval(env, ba, target_bw)
      #print("Minbw invert : mid - {}, Q - {}, target - {}".format(mid, Q, target_bw))
      if Q >= 1 - MINBW_FEAS_EPS:
        wmax = mid
      else:
        wmin = mid
    return _memo_put(_mbw_invert_cache, _mkey, (wmax, Q), 32)


def _init_slo_worker(env, worker_outdir):
    global _slo_worker_env, outdir
    for _thread_var in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS",
                        "MKL_NUM_THREADS", "NUMEXPR_NUM_THREADS"):
        os.environ[_thread_var] = "1"
    try:
        import threadpoolctl
        threadpoolctl.threadpool_limits(1)
    except ImportError:
        pass
    _slo_worker_env = env
    outdir = worker_outdir


def _srpt_expected_cost(env, ba2, size):
    """Expected total spend for a size-slot flow under a frozen SRPT table.
    Each remaining-size state needs exactly one win; a win at bid b pays the
    conditional mean price E[price | price <= b], losses pay nothing."""
    cost = 0.0
    for k in range(1, int(size) + 1):
        i = np.searchsorted(env.cdf_b, ba2[min(k, len(ba2) - 1)], side='left')
        i = min(i, len(env.cdf_b) - 1)
        cost += env.exp_bid[i]
    return cost


def _solve_slo_spec(line):
    """Invert and save one independent SLO inside a worker process.

    Row formats:
      cls 1: slo_id,1,size,slowdown
      cls 2: slo_id,2,size,slack,target_q
      cls 3: slo_id,3,size,bw  (legacy slo_id,3,bw also accepted)

    Feasibility only: the smallest w whose policy meets the target is saved,
    unconditionally.
    """
    part = [p.strip() for p in line.split(',')]
    slo_id = int(part[0])
    cls = int(part[1])
    env = _slo_worker_env
    print("************************************************************************************", flush=True)
    print(line, flush=True)
    print("Inverting SLO with ID : {}".format(slo_id), flush=True)
    print("************************************************************************************", flush=True)

    if cls == 1:
        n_fl = int(part[2])
        target = float(part[3])
        w, act = slo_invert_srpt(env, n_fl, target)
        X, ba2 = srpt_solve(env, w)
        srpt_save(slo_id, X, ba2)
        detail = ("w=%.0f, P(slowdown<=%g)=%g (target=%g)"
                  % (w * BASE_PENALTY, target, act, SRPT_TARGET_Q))
    elif cls == 2:
        n_fl = int(part[2])
        n_dl = int(part[3])
        target = float(part[4])
        w, act = slo_invert_deadline(env, n_fl, n_dl - 1, target) # Kep a buffer of 2 slacks
        X, Y, ba, Vs = deadline_solve(env, w)
        deadline_save(slo_id, X, Y, ba)
        detail = "w=%.0f, deadline meet Q<=%g" % (w * BASE_REWARD, act)
    elif cls == 3:
        if len(part) >= 4:
            target = float(part[3])
        else:
            target = float(part[2])
        w, act = slo_invert_minbw(env, target)
        R, ba = minbw_solve(env, w)
        minbw_save(slo_id, ba)
        detail = "w=%.0f, minbw percentile<=%g" % (w, act)
    else:
        return line, slo_id, cls, 0.0, None, None, "WARN: unknown SLO class '%s', skipped" % cls

    return line, slo_id, cls, target, act, w, detail


def run_slo(env, spec_path, workers):
    want = {}   # class -> (w_star, attainable, detail)
    with open(spec_path) as f:
        specs = [line.strip() for line in f
                 if line.strip() and not line.lstrip().startswith('#')]

    worker_count = max(1, min(workers, len(specs)))
    print("Inverting {} SLOs with {} worker processes".format(len(specs), worker_count),
          flush=True)
    if worker_count == 1:
        _init_slo_worker(env, outdir)
        for spec in specs:
            line, slo_id, cls, target, act, w, detail = _solve_slo_spec(spec)
            print("Completed SLO ID {}: {}".format(slo_id, detail), flush=True)
            if w is not None:
                want[cls] = (target, act, w, detail)
    else:
        with ProcessPoolExecutor(max_workers=worker_count,
                                 initializer=_init_slo_worker,
                                 initargs=(env, outdir)) as executor:
            futures = [executor.submit(_solve_slo_spec, spec) for spec in specs]
            done = 0
            for fut in as_completed(futures):
                line, slo_id, cls, target, act, w, detail = fut.result()
                done += 1
                print("Completed SLO ID {} ({}/{}): {}".format(
                    slo_id, done, len(specs), detail), flush=True)
                if w is not None:
                    want[cls] = (target, act, w, detail)

    prev = {}
    out_path = "slo_rewards.csv"
    if os.path.exists(out_path):
        with open(out_path) as f:
            next(f, None)
            for line in f:
                p = line.strip().split(',')
                if len(p) >= 2:
                    prev[p[0]] = float(p[1])

    with open(out_path, 'w') as f:
        f.write("class,w,w_star,attainable\n")
        for cls, (target, act, w, detail) in sorted(want.items()):
            f.write("%s,%.6g,%.6g,%.6g\n" % (cls, target, act, w))
            print(detail)

def group_run_slo(env, spec_path):

    want = {}   # class -> (w_star, attainable, detail)
    with open(spec_path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            part = [p.strip() for p in line.split(',')]
            # Slo ID,  Type of SLO, state-0 low, state-0 high, state-1 low, state-1 high, ...., Q
            slo_id = int(part[0])
            cls = int(part[1])
            target = float(part[-1])
            state_sp = [1, 2, 1] # 1-SRPT, 2-Deadline, 3-min_bw

            if cls == 1:
                lo_b = [int(part[2])]
                hi_b = [int(part[3])]

                w, act = group_slo_invert_srpt(env, lo_b[0], hi_b[0] , target)
                detail = "w=%.0f, E[slowdown]<=%g" % (w*BASE_PENALTY, act)
                X, ba2 = srpt_solve(env, w)
                srpt_save(slo_id, X, ba2)

                if (debug == 1):
                  # SRPT
                  fig, ax = plt.subplots(tight_layout=True)
                  ax.plot(X, ba2)
                  ax.set_xlabel('Remaining slots')
                  ax.set_ylabel('Bid')
                  ax.set_title('SRPT bid strategy for SLO ID : {} (penalty={:.0f})'.format(slo_id, BASE_PENALTY*w))
                  plt.show()

            elif cls == 2:
                lo_b = [int(part[2]), int(part[4])]
                hi_b = [int(part[3]), int(part[5])]
                w, act = group_slo_invert_deadline(env, lo_b[0], hi_b[0], lo_b[1] - 1, hi_b[1] - 1, target) # Kep a buffer of 2 slacks
                detail = ("w=%.0f, deadline miss<=%g" % (w*BASE_REWARD, act))
                # Evaluate policy on w
                X, Y, ba, Vs = deadline_solve(env, w)
                deadline_save(slo_id, X, Y, ba)

                if (debug == 1):
                  fig, ax = plt.subplots(figsize=(8, 6))
                  heatmap = ax.tricontourf(X, Y, np.maximum(ba, 1), levels=100)
                  cbar = fig.colorbar(heatmap, ax=ax)
                  cbar.ax.tick_params(labelsize=11)
                  cbar.set_label('Bid Value', fontsize=13)
                  ax.tick_params(axis='both', which='major', labelsize=11)
                  ax.spines['top'].set_visible(False)
                  ax.spines['right'].set_visible(False)
                  ax.set_title('Deadline Bidding Policy for SLO ID : {} (reward={:.0f})'.format(slo_id, BASE_REWARD*w))
                  ax.set_xlabel('Remaining Flow Size (RTTs)', fontsize=13)
                  ax.set_ylabel('Remaining Slack (RTTs)', fontsize=13)
                  plt.show()

            elif cls == 3:
                w, act = slo_invert_minbw(env, target)
                detail = ("w=%.0f, deadline miss<=%g" % (w, act))
                # Evaluate policy on w
                R, ba= minbw_solve(env, w)
                minbw_save(slo_id, ba)

            else:
                print("WARN: unknown SLO class '%s', skipped" % cls)
                continue
            # several ranges per class: the most demanding one sets the reward
            want[cls] = (target,act, w, detail)

    prev = {}
    out_path = "group_slo_rewards.csv"
    if os.path.exists(out_path):
        with open(out_path) as f:
            next(f, None)
            for line in f:
                p = line.strip().split(',')
                if len(p) >= 2:
                    prev[p[0]] = float(p[1])

    with open(out_path, 'w') as f:
        f.write("class,w,w_star,attainable\n")
        for cls, (target, act, w, detail) in sorted(want.items()):
            f.write("%s,%.6g,%.6g,%.6g\n" % (cls, target, act, w))
            print(detail)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def main():
    global outdir, minbw, w_srpt, w_dl
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--mode', choices=['slo', 'group_slo', 'default'], default='default')
    ap.add_argument('--cdf', default='ewma_bid_cdf.txt')
    ap.add_argument('--spec', default=None, help='SLO target spec for --mode slo (default scripts/slo_targets.csv)')
    ap.add_argument('--group-spec', default=None, help='group SLO spec for --mode group_slo (default scripts/group_slo_targets.csv)')
    ap.add_argument('--id', type=int, default=0, help='strategy CSV id suffix')
    ap.add_argument('--outdir', default='src/internet/model',
                    help='bank: where to write tables + guild_manifest.csv')
    ap.add_argument('--workers', type=int, default=min(10, os.cpu_count() or 1),
                    help='parallel worker processes for --mode slo')
    ap.add_argument('--minbw-target', type=float, default=minbw,
                    help='--mode default: link share the min-bandwidth table aims for '
                         '(the paper-era fitter aimed at 0.2 to hold a 10%% target; default %g)' % minbw)
    ap.add_argument('--w-srpt', type=float, default=w_srpt,
                    help='--mode default: entitlement (penalty weight) of the latency table (default %g)' % w_srpt)
    ap.add_argument('--w-dl', type=float, default=w_dl,
                    help='--mode default: entitlement (reward weight) of the deadline table (default %g)' % w_dl)

    args = ap.parse_args()
    outdir = os.path.abspath(args.outdir)
    minbw, w_srpt, w_dl = args.minbw_target, args.w_srpt, args.w_dl

    env = PriceEnv(args.cdf)
    print("Average Price")
    print(env.avg_price)


    print("Generating default bidding policies : SRPT ({}), Deadline ({}), MinBw target {:.0f}%".format(w_srpt*BASE_PENALTY, w_dl*BASE_REWARD, 100*minbw))
    X, Y, ba, Vs = deadline_solve(env, w_dl)
    deadline_save(0, X, Y, ba)
    X2, ba2 = srpt_solve(env, w_srpt)
    srpt_save(0, X2, ba2)
    w_bw, act = slo_invert_minbw(env, minbw)
    R, ba3= minbw_solve(env, w_bw)
    minbw_save(0, ba3)


    if (debug == 1):
      # SRPT
      fig, ax = plt.subplots(tight_layout=True)
      ax.plot(X2, ba2)
      ax.set_xlabel('Remaining slots')
      ax.set_ylabel('Bid')
      ax.set_title('SRPT bid strategy (penalty={:.0f})'.format(w_srpt*BASE_PENALTY))
      plt.show()

      # Deadline
      fig, ax = plt.subplots(figsize=(8, 6))
      heatmap = ax.tricontourf(X, Y, np.maximum(ba, 1), levels=100)
      cbar = fig.colorbar(heatmap, ax=ax)
      cbar.ax.tick_params(labelsize=11)
      cbar.set_label('Bid Value', fontsize=13)
      ax.tick_params(axis='both', which='major', labelsize=11)
      ax.spines['top'].set_visible(False)
      ax.spines['right'].set_visible(False)
      ax.set_title('Bidding Policy (w={:.0f})'.format(w_dl*BASE_REWARD))
      ax.set_xlabel('Remaining Flow Size (RTTs)', fontsize=13)
      ax.set_ylabel('Remaining Slack (RTTs)', fontsize=13)
      plt.show()

      # Min_bw
      fig, ax = plt.subplots(tight_layout=True)
      ax.plot(R, ba3)
      ax.set_xlabel('Bandwidth')
      ax.set_ylabel('Bid')
      ax.set_title('Minbw bid strategy (w={:.0f})'.format(w_minbw))
      plt.show()

    spec = args.spec or os.path.join(_NS3_ROOT, "scripts", "slo_targets.csv")
    gspec = args.group_spec or os.path.join(_NS3_ROOT, "scripts", "group_slo_targets.csv")
    if args.mode == 'slo':
        print("Now generating SLO-specific bid startegies for flows") 
        run_slo(env, spec, args.workers)

    elif args.mode == 'group_slo':
        print("Now generating SLO-specific bid startegies for groups") 
        group_run_slo(env, gspec)

if __name__ == '__main__':
    main()
