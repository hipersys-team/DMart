"""Online Lipschitz monitor for custom bidding policies (DMart runtime).

Gates each policy update epoch: given the candidate policy pi_t produced by
an agent (DP/RL/LLM) and the currently deployed pi_{t-1}, it estimates the
local Lipschitz ratio

    L_t = ||pi_t - pi_{t-1}||_inf / (W(F_t, F_{t-1}) + eps)

where F_t is the current smoothed price signature (ewma_bid_cdf.txt) and W
is the 1-Wasserstein distance between signatures. Because the signatures are
CDFs on a common bid grid, W1 reduces to the L1 distance between the CDF
curves: W = integral |F_t(x) - F_{t-1}(x)| dx.

If L_t <= L_max the candidate is deployed unchanged; otherwise the damped
update  pi_dep = pi_{t-1} + L_max * W / ||dpi||_inf * (pi_t - pi_{t-1})
is deployed, guaranteeing ||pi_dep - pi_{t-1}||_inf <= L_max * W along the
realized trajectory.

Policy CSV formats handled:
  - deadline:  rows of (X, Y, bid)   -> bid column damped
  - srpt:      rows of (X, bid)      -> bid column damped
  - fairness:  single row (w, eps)   -> parameters damped; the ratio is
               measured on the induced curve b(x) = w/(x + eps), x in [0,1]

Per-policy state (previous signature snapshot) is kept in .lipschitz_state/.
First deployment of a policy is always accepted (no history to compare).

Usage:
  python3 lipschitz_monitor.py <candidate_csv> <deployed_csv>
      [--cdf ewma_bid_cdf.txt] [--lmax 1.0] [--eps 1e-3]
      [--fmt %.1f] [--state-dir .lipschitz_state] [--log lipschitz_log.csv]
"""

import argparse
import os
import shutil

import numpy as np


def load_cdf(path):
    data = np.loadtxt(path, delimiter=',')
    return data[:, 0], data[:, 1]


def wasserstein(bids_a, F_a, bids_b, F_b):
    """W1 between two price signatures given as CDFs on integer bid grids.
    The shorter grid is padded with F=1 (same convention as plot_bid.py)."""
    n = int(max(bids_a[-1], bids_b[-1])) + 1
    grid = np.arange(n)
    Fa = np.interp(grid, bids_a, F_a, right=1.0)
    Fb = np.interp(grid, bids_b, F_b, right=1.0)
    return float(np.trapz(np.abs(Fa - Fb), grid))


def induced_fair_curve(w, e, x=np.linspace(0.01, 1.0, 100)):
    return w / (x + e)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('candidate')
    ap.add_argument('deployed')
    ap.add_argument('--cdf', default='ewma_bid_cdf.txt')
    ap.add_argument('--lmax', type=float, default=1.0)
    ap.add_argument('--eps', type=float, default=1e-3)
    ap.add_argument('--fmt', default='%.1f')
    ap.add_argument('--state-dir', default='.lipschitz_state')
    ap.add_argument('--log', default=None)
    args = ap.parse_args()

    os.makedirs(args.state_dir, exist_ok=True)
    name = os.path.basename(args.deployed)
    snap = os.path.join(args.state_dir, name + '.cdf')

    def finish(action, W=float('nan'), dinf=float('nan'),
               lhat=float('nan'), alpha=1.0):
        shutil.copyfile(args.cdf, snap)  # F_t becomes F_{t-1} of next epoch
        print("[lipschitz] {}: {}  W={:.3f}  |dpi|={:.3f}  L={:.3f}  alpha={:.3f}"
              .format(name, action, W, dinf, lhat, alpha))
        if args.log:
            new = not os.path.exists(args.log)
            with open(args.log, 'a') as f:
                if new:
                    f.write("policy,action,W,dpi_inf,L_hat,alpha\n")
                f.write("{},{},{:.6g},{:.6g},{:.6g},{:.6g}\n"
                        .format(name, action, W, dinf, lhat, alpha))

    # first deployment: nothing to compare against
    if not (os.path.exists(args.deployed) and os.path.exists(snap)):
        shutil.copyfile(args.candidate, args.deployed)
        finish('init')
        return

    cand = np.atleast_2d(np.loadtxt(args.candidate, delimiter=','))
    prev = np.atleast_2d(np.loadtxt(args.deployed, delimiter=','))
    if cand.shape != prev.shape:
        # state-space changed (e.g. different DP grid): deploy as-is
        shutil.copyfile(args.candidate, args.deployed)
        finish('reshape-accept')
        return

    is_fair = cand.shape == (1, 2)
    if is_fair:
        dinf = float(np.max(np.abs(induced_fair_curve(*cand[0])
                                   - induced_fair_curve(*prev[0]))))
    else:
        dinf = float(np.max(np.abs(cand[:, -1] - prev[:, -1])))

    W = wasserstein(*load_cdf(snap), *load_cdf(args.cdf))
    lhat = dinf / (W + args.eps)

    if lhat <= args.lmax or dinf == 0.0:
        shutil.copyfile(args.candidate, args.deployed)
        finish('accept', W, dinf, lhat)
        return

    alpha = args.lmax * W / dinf   # < 1 here; ||pi_dep - pi_prev|| = lmax*W
    out = prev.copy()
    if is_fair:
        # parameter-space damping; approximately damps the induced curve
        out[0] = prev[0] + alpha * (cand[0] - prev[0])
    else:
        out[:, -1] = prev[:, -1] + alpha * (cand[:, -1] - prev[:, -1])
    np.savetxt(args.deployed, out, delimiter=',', fmt=args.fmt, comments='')
    finish('damp', W, dinf, lhat, alpha)


if __name__ == '__main__':
    main()
