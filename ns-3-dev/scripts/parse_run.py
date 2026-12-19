#!/usr/bin/env python3
"""Parse one DMart ns-3 simulation log into a JSON metrics summary.

Every market-simulator-fattree-*.cc program prints, at the end of the run,
a fixed set of summary lines (via NS_LOG_INFO, i.e. on stderr, so capture
runs with `2>&1`):

  Noted flows : N
  Noted SRPT flows : N Average FCT : <us> Normalized : <x>
  Noted deadline flows : N Deadlines met : M Percentage met : <pct>
  Noted throughput flows : N Tail min bw : <x> % below min bw : <f> 95th percentile bw : <x>
  Noted SLO flows : N SLOs met : M Percentage met : <pct>        (slo_test=1 only)
  Total coflows : N Average CCT : <us> Normalized : <x>

plus one line per finished flow / coflow:

  Flow : <fid> [SLO ID : <id>] Type : <t> FCT : <us> Normalized : <x> Deadline : <us> [min_bw : <bw>] (Deadline|SLO) met? : <0|1>
  Coflow : <aid> Noted CCT : <us> Normalized CCT : <x>

Flow types: 0 = min-bandwidth (fairness), 1 = latency/SRPT, 2 = deadline,
3 = coflow member, 4 = best effort.

Usage:
  python3 scripts/parse_run.py RUN.log [--json OUT.json] [--label NAME]

The JSON has the aggregate metrics the paper plots (avg/normalized FCT of
latency flows, deadline miss %, avg/normalized CCT, tail and 95th-pct min
bandwidth, SLO miss %) and per-type flow counts. Per-flow distributions
(p99 FCT etc.) are recomputed from the per-flow lines when present.
"""
import argparse
import json
import re
import sys

import numpy as np

SUMMARY = {
    'noted_flows': re.compile(r'Noted flows : (\d+)'),
    'srpt': re.compile(r'Noted SRPT flows : (\d+) Average FCT : ([-\d.eE+na]+) Normalized : ([-\d.eE+na]+)'),
    'deadline': re.compile(r'Noted deadline flows : (\d+) Deadlines met : (\d+) Percentage met : ([-\d.eE+na]+)'),
    'bw': re.compile(r'Noted throughput flows : (\d+) Tail min bw : ([-\d.eE+na]+) % below min bw : ([-\d.eE+na]+)(?: 95th percentile bw : ([-\d.eE+na]+))?'),
    'slo': re.compile(r'Noted SLO flows : (\d+) SLOs met : (\d+) Percentage met : ([-\d.eE+na]+)'),
    'coflow': re.compile(r'Total coflows : (\d+) Average CCT : ([-\d.eE+na]+) Normalized : ([-\d.eE+na]+)'),
    'generated': re.compile(r'Generated flows : (\d+) Completed \(noted\) : (\d+) Missing : (\d+)'),
}
FLOW_RE = re.compile(
    r'Flow : (\d+)(?: SLO ID : (\d+))? Type : (\d+) FCT : ([-\d.eE+]+) Normalized : ([-\d.eE+]+)'
    r' Deadline : ([-\d.eE+]+)(?: min_bw : ([-\d.eE+]+))? (?:Deadline|SLO) met\? : (\d)')
COFLOW_RE = re.compile(r'Coflow : (\d+) Noted CCT : ([-\d.eE+]+) Normalized CCT : ([-\d.eE+]+)')
PRICE_RE = re.compile(r'^Average Price\s*$')


def _f(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return float('nan')


def parse(path):
    out = {'log': path, 'flows': {'count_by_type': {}}, 'per_flow_available': False}
    fcts = {t: [] for t in range(5)}
    nfcts = {t: [] for t in range(5)}
    dl_total = dl_missed = 0
    slo_total = slo_missed = 0
    ccts, nccts = [], []
    with open(path, errors='replace') as f:
        for line in f:
            m = FLOW_RE.search(line)
            if m:
                fid, sloid, ftype, fct, nfct, dl, mbw, met = m.groups()
                ftype = int(ftype)
                if ftype in fcts:
                    fcts[ftype].append(float(fct))
                    nfcts[ftype].append(float(nfct))
                if sloid is not None and int(sloid) != 0:
                    slo_total += 1
                    slo_missed += (met == '0')
                elif ftype == 2:
                    dl_total += 1
                    dl_missed += (met == '0')
                continue
            m = COFLOW_RE.search(line)
            if m:
                ccts.append(float(m.group(2)))
                nccts.append(float(m.group(3)))
                continue
            for key, rx in SUMMARY.items():
                m = rx.search(line)
                if m:
                    out.setdefault('summary_raw', {})[key] = [g for g in m.groups()]
                    break

    s = out.get('summary_raw', {})
    if 'srpt' in s:
        out['latency'] = {'n': int(s['srpt'][0]), 'avg_fct_us': _f(s['srpt'][1]), 'avg_norm_fct': _f(s['srpt'][2])}
    if 'deadline' in s:
        n, met, pct = int(s['deadline'][0]), int(s['deadline'][1]), _f(s['deadline'][2])
        out['deadline'] = {'n': n, 'met': met, 'pct_met': pct, 'miss_rate_pct': (100.0 - pct) if n else float('nan')}
    if 'bw' in s:
        out['min_bw'] = {'n': int(s['bw'][0]), 'tail_min_bw': _f(s['bw'][1]), 'frac_below_target': _f(s['bw'][2]),
                         'p95_bw': _f(s['bw'][3]) if s['bw'][3] is not None else float('nan')}
    if 'slo' in s:
        n, met, pct = int(s['slo'][0]), int(s['slo'][1]), _f(s['slo'][2])
        out['slo'] = {'n': n, 'met': met, 'pct_met': pct, 'miss_rate_pct': (100.0 - pct) if n else float('nan')}
    if 'coflow' in s:
        out['coflow'] = {'n': int(s['coflow'][0]), 'avg_cct_us': _f(s['coflow'][1]), 'avg_norm_cct': _f(s['coflow'][2])}
    if 'generated' in s:
        out['flows']['generated'] = int(s['generated'][0])
        out['flows']['completed'] = int(s['generated'][1])
        out['flows']['missing'] = int(s['generated'][2])
    if 'noted_flows' in s:
        out['flows']['noted'] = int(s['noted_flows'][0])

    # Per-flow distributions (when the per-flow lines were captured).
    if any(len(v) for v in fcts.values()):
        out['per_flow_available'] = True
        for t, name in [(0, 'minbw'), (1, 'latency'), (2, 'deadline'), (3, 'coflow'), (4, 'besteffort')]:
            out['flows']['count_by_type'][name] = len(fcts[t])
            if fcts[t]:
                a = np.asarray(fcts[t]); b = np.asarray(nfcts[t])
                out.setdefault('per_flow', {})[name] = {
                    'n': int(a.size), 'mean_fct_us': float(a.mean()), 'p50_fct_us': float(np.percentile(a, 50)),
                    'p99_fct_us': float(np.percentile(a, 99)), 'mean_norm_fct': float(b.mean()),
                    'p99_norm_fct': float(np.percentile(b, 99))}
        if dl_total:
            out.setdefault('per_flow', {})['deadline_miss_rate_pct'] = 100.0 * dl_missed / dl_total
        if slo_total:
            out.setdefault('per_flow', {})['slo_miss_rate_pct'] = 100.0 * slo_missed / slo_total
        if ccts:
            a = np.asarray(ccts); b = np.asarray(nccts)
            out.setdefault('per_flow', {})['coflow'] = {'n': int(a.size), 'mean_cct_us': float(a.mean()),
                                                        'p99_cct_us': float(np.percentile(a, 99)),
                                                        'mean_norm_cct': float(b.mean())}
    out.pop('summary_raw', None)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('log')
    ap.add_argument('--json', help='write summary here (default: stdout)')
    ap.add_argument('--label', help='free-form label stored in the summary (e.g. scheme/load)')
    args = ap.parse_args()
    out = parse(args.log)
    if args.label:
        out['label'] = args.label
    text = json.dumps(out, indent=2, sort_keys=True)
    if args.json:
        with open(args.json, 'w') as f:
            f.write(text + '\n')
    else:
        print(text)
    if 'latency' not in out and 'deadline' not in out and 'coflow' not in out:
        print('WARN: no summary lines found in {} (was stderr captured with 2>&1?)'.format(args.log), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
