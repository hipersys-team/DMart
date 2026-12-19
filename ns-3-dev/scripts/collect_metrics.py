"""Collect per-scenario summary CSVs from market-simulator run logs.

Appends one row (SNo + one value per baseline) to six CSVs in --outdir:
  summary_avg_fct.csv           mean FCT, short/SRPT flows (type 1)
  summary_tail_fct.csv          p99 FCT, short/SRPT flows (type 1)
  summary_deadlines_missed.csv  % deadline flows (type 2) that missed
  summary_avg_cct.csv           mean coflow completion time
  summary_tail_cct.csv          p99 coflow completion time
  summary_min_bw.csv            tail (worst) min bandwidth, fairness flows

Baselines are given as name=logfile pairs; column order follows the command
line. Metrics come from the per-flow "Flow : ..." lines, the "Coflow : ..."
lines, and the "Noted throughput flows" summary line (needs stderr captured,
i.e. run ns3 with 2>&1).

Usage:
  python3 collect_metrics.py --sno 0 --outdir full_runs \
      Market=full_runs/run0_market.txt pfabric=full_runs/run0_pfabric.txt ...
"""

import argparse
import os
import re

import numpy as np

FLOW_RE = re.compile(
    r'Flow : \d+ Type : (\d+) FCT : ([-\d.eE+]+) Normalized : [-\d.eE+]+'
    r' Deadline : [-\d.eE+]+ Deadline met\? : (\d)')
COFLOW_RE = re.compile(r'Coflow : \d+ Noted CCT : ([-\d.eE+]+)')
MINBW_RE = re.compile(r'Noted throughput flows : (\d+) Tail min bw : ([-\d.eE+]+)')

NAN = float('nan')


def parse_log(path):
    metrics = dict.fromkeys(
        ['avg_fct', 'tail_fct', 'deadlines_missed',
         'avg_cct', 'tail_cct', 'min_bw'], NAN)
    if not os.path.exists(path):
        print("WARN: missing log {}".format(path))
        return metrics

    fcts, ccts = [], []
    dl_total = dl_missed = 0
    with open(path) as f:
        for line in f:
            m = FLOW_RE.search(line)
            if m:
                ftype, fct, met = int(m.group(1)), float(m.group(2)), int(m.group(3))
                if ftype == 1:
                    fcts.append(fct)
                elif ftype == 2:
                    dl_total += 1
                    dl_missed += (met == 0)
                continue
            m = COFLOW_RE.search(line)
            if m:
                ccts.append(float(m.group(1)))
                continue
            m = MINBW_RE.search(line)
            if m and int(m.group(1)) > 0:
                metrics['min_bw'] = float(m.group(2))

    if fcts:
        metrics['avg_fct'] = float(np.mean(fcts))
        metrics['tail_fct'] = float(np.percentile(fcts, 99))
    if dl_total:
        metrics['deadlines_missed'] = 100.0 * dl_missed / dl_total
    if ccts:
        metrics['avg_cct'] = float(np.mean(ccts))
        metrics['tail_cct'] = float(np.percentile(ccts, 99))
    return metrics


def append_row(path, header, row):
    new = not os.path.exists(path)
    with open(path, 'a') as f:
        if new:
            f.write(','.join(header) + '\n')
        f.write(','.join(row) + '\n')


def fmt(v):
    return '' if np.isnan(v) else '{:.6g}'.format(v)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sno', required=True)
    ap.add_argument('--outdir', default='full_runs')
    ap.add_argument('runs', nargs='+', help='name=logfile pairs, in column order')
    args = ap.parse_args()

    names, logs = zip(*(r.split('=', 1) for r in args.runs))
    parsed = [parse_log(p) for p in logs]

    header = ['SNo'] + list(names)
    for metric in ['avg_fct', 'tail_fct', 'deadlines_missed',
                   'avg_cct', 'tail_cct', 'min_bw']:
        row = [args.sno] + [fmt(p[metric]) for p in parsed]
        append_row(os.path.join(args.outdir, 'summary_{}.csv'.format(metric)),
                   header, row)
    print("summary CSVs updated in {}".format(args.outdir))


if __name__ == '__main__':
    main()
