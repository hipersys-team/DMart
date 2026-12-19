#!/usr/bin/env python3
"""Run a DMart simulation and keep its bidding policies up to date.

DMart's senders bid from policy tables (src/internet/model/*_bid_strategy_*.csv).
The tables are fitted to the distribution of clearing prices the market
produces, so they have to be refitted whenever the workload changes: that is
the "market loop" of the paper (one iteration per epoch). This script runs it
for any ns-3 program in scratch/ that writes price samples
(results/AITraces/maxbid-*.dat; DmartHelper::WritePriceSamples does that).

  python3 scripts/dmart_loop.py --sim dmart-example --rounds 3
  python3 scripts/dmart_loop.py --sim dmart-example --rounds 1 --refit never
  python3 scripts/dmart_loop.py --sim my-sim --rounds 5 --refit after-each \\
          --gamma 0.5 --minbw-target 0.2 -- --load=0.8 --seed=3

Each round: run the simulation, then (unless --refit never) update the price
CDF with the new samples and refit the tables. Outputs go to --out/round_N/
(the program's stdout, its price samples and a copy of the tables it used);
--out/avg_price.txt gets one line per refit with the average clearing price,
the quantity Appendix C.3 of the paper tracks for convergence.

Knobs:
  --refit after-each   refit after every round (default; the paper's protocol)
          final        refit once, after the last round
          never        keep the tables fixed (use DMart as a frozen baseline)
  --gamma G            weight of the newest price sample in the EWMA (0.5 default,
                       0.75 for fast-changing workloads)
  --minbw-target X     link share the min-bandwidth policy aims for (0.2 holds a
                       10% target with margin; see docs/BIDDING_POLICIES.md)
  --w-srpt / --w-dl    entitlements of the latency and deadline policies
  --tables DIR         where the tables live (default src/internet/model, where
                       the simulators read them); --seed-tables copies a known
                       good starting point there first (experiments/seed_state/policies)
Everything after "--" is passed to the simulation unchanged.
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
NS3 = os.path.dirname(HERE)
TABLES = ['dl_bid_strategy_0.csv', 'srpt_bid_strategy_0.csv', 'srpt_bid_strategy_1.csv', 'fair_bid_strategy_0.csv']


def run(cmd, log=None, cwd=NS3):
    print('  $', ' '.join(cmd), flush=True)
    with open(log, 'w') if log else open(os.devnull, 'w') as out:
        r = subprocess.run(cmd, cwd=cwd, stdout=out if log else None, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        sys.exit('command failed (exit %d)%s' % (r.returncode, ': see ' + log if log else ''))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sim', required=True, help='scratch program name, e.g. dmart-example')
    ap.add_argument('--rounds', type=int, default=1)
    ap.add_argument('--refit', choices=['after-each', 'final', 'never'], default='after-each')
    ap.add_argument('--gamma', type=float, default=0.5)
    ap.add_argument('--minbw-target', type=float, default=0.2)
    ap.add_argument('--w-srpt', type=float, default=1.2)
    ap.add_argument('--w-dl', type=float, default=0.75)
    ap.add_argument('--results', default='results', help='where the simulation writes AITraces/ (its --results)')
    ap.add_argument('--out', default='dmart_loop_out')
    ap.add_argument('--tables', default=os.path.join(NS3, 'src', 'internet', 'model'))
    ap.add_argument('--seed-tables', default=None,
                    help='copy the tables in this directory to --tables before round 1 '
                         '(e.g. ../experiments/seed_state/policies)')
    ap.add_argument('--python', default=sys.executable)
    ap.add_argument('sim_args', nargs=argparse.REMAINDER, help='arguments for the simulation, after --')
    a = ap.parse_args()
    sim_args = [x for x in a.sim_args if x != '--']
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    results = os.path.join(NS3, a.results)

    if a.seed_tables:
        for t in TABLES:
            src = os.path.join(a.seed_tables, t)
            if os.path.exists(src):
                shutil.copy(src, os.path.join(a.tables, t))
        print('seeded tables from', a.seed_tables)
    if not os.path.exists(os.path.join(NS3, 'ewma_bid_cdf.txt')):
        # cold start: a linear price ramp (Appendix C.3 of the paper)
        run([a.python, os.path.join(HERE, 'plot_bid.py'), '0', '0'])

    for k in range(1, a.rounds + 1):
        rdir = os.path.join(out, 'round_%d' % k)
        os.makedirs(os.path.join(rdir, 'tables_used'), exist_ok=True)
        for t in TABLES:
            p = os.path.join(a.tables, t)
            if os.path.exists(p):
                shutil.copy(p, os.path.join(rdir, 'tables_used', t))
        print('round %d/%d: simulate' % (k, a.rounds))
        shutil.rmtree(results, ignore_errors=True)
        run([a.python, os.path.join(NS3, "ns3"), "run", "--no-build", a.sim + (' -- ' + ' '.join(sim_args) if sim_args else '')],
            log=os.path.join(rdir, 'sim.log'))
        samples = glob.glob(os.path.join(results, 'AITraces', 'maxbid-*.dat'))
        if samples:
            os.makedirs(os.path.join(rdir, 'AITraces'), exist_ok=True)
            for s in samples:
                shutil.copy(s, os.path.join(rdir, 'AITraces'))
        refit = a.refit == 'after-each' or (a.refit == 'final' and k == a.rounds)
        if not refit:
            print('round %d: tables kept' % k)
            continue
        if not samples:
            print('round %d: no price samples in %s/AITraces, tables kept' % (k, results))
            continue
        print('round %d: refit bidding policies' % k)
        run([a.python, os.path.join(HERE, 'plot_bid.py'), '0', '1', '--results', results, '--gamma', str(a.gamma)],
            log=os.path.join(rdir, 'price_update.log'))
        run([a.python, os.path.join(HERE, 'bid_dp.py'), '--mode', 'default', '--outdir', a.tables,
             '--minbw-target', str(a.minbw_target), '--w-srpt', str(a.w_srpt), '--w-dl', str(a.w_dl)],
            log=os.path.join(rdir, 'refit.log'))
        # coflows bid from table slot 1, kept equal to the latency table (slot 0)
        shutil.copy(os.path.join(a.tables, 'srpt_bid_strategy_0.csv'), os.path.join(a.tables, 'srpt_bid_strategy_1.csv'))
        for line in open(os.path.join(rdir, 'refit.log')):
            pass
        try:
            import numpy as np
            d = np.loadtxt(os.path.join(NS3, 'ewma_bid_cdf.txt'), delimiter=',')
            F = np.insert(d[:, 1], 0, 0.0)
            avg = float(np.sum(np.diff(F) * d[:, 0]))
            with open(os.path.join(out, 'avg_price.txt'), 'a') as f:
                f.write('%d %.2f\n' % (k, avg))
            print('round %d: average clearing price %.1f' % (k, avg))
        except Exception as e:  # numpy missing or file absent: the refit itself already succeeded
            print('round %d: refit done (average price not computed: %s)' % (k, e))
    print('done; per-round outputs in', out)


if __name__ == '__main__':
    main()
