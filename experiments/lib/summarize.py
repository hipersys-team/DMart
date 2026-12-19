#!/usr/bin/env python3
"""Merge the per-run JSON summaries of an experiment into one CSV.

Usage: python3 summarize.py EXPERIMENT_OUTDIR [--csv summary.csv]

Walks EXPERIMENT_OUTDIR/**/logs/*.json (written by scripts/parse_run.py via
experiments/lib/common.sh:run_sim) and emits one row per run with the
run name split into its "key=value" parts (e.g. l0.5_pfabric ->
load=0.5, scheme=pfabric) plus the headline metrics the paper plots.
"""
import argparse
import csv
import glob
import json
import os
import re

COLS = ['job', 'name', 'scheme', 'load', 'epoch', 'variant',
        'avg_fct_us', 'avg_norm_fct', 'p99_fct_us',
        'deadline_miss_pct', 'deadline_n',
        'avg_cct_us', 'avg_norm_cct', 'coflow_n',
        'tail_min_bw', 'p95_bw', 'frac_below_bw_target',
        'slo_miss_pct', 'slo_n', 'be_avg_fct_us', 'noted_flows', 'wall_s']

SCHEMES = ['dmart_fifo', 'dmart_prio', 'reno', 'pfabric', 'd2tcp', 'dctcp', 'pq', 'sincronia', 'homa', 'xpass', 'ndp']


def split_name(name):
    """l0.5_dmart_fifo_warm2 -> load 0.5, scheme dmart_fifo, variant warm2."""
    out = {'scheme': '', 'load': '', 'epoch': '', 'variant': ''}
    rest = name
    # warm-up marker first, so "best_dmart_fifo_warm3" is a warm-up whatever its prefix
    m = re.search(r'(^|_)(warm\d+)(_|$)', rest)
    if m:
        out['variant'] = m.group(2)
        rest = (rest[:m.start()] + '_' + rest[m.end():]).strip('_')
    for s in sorted(SCHEMES, key=len, reverse=True):
        m = re.search(r'(^|_)' + re.escape(s) + r'(_|$)', rest)
        if m:
            out['scheme'] = s
            rest = (rest[:m.start()] + '_' + rest[m.end():]).strip('_')
            break
    m = re.search(r'(^|_)l(\d*\.?\d+)(_|$)', rest)
    if m:
        out['load'] = m.group(2)
        rest = (rest[:m.start()] + '_' + rest[m.end():]).strip('_')
    m = re.search(r'(^|_)e(\d+)(_|$)', rest)
    if m:
        out['epoch'] = m.group(2)
        rest = (rest[:m.start()] + '_' + rest[m.end():]).strip('_')
    rest = re.sub(r'_+', '_', rest).strip('_')
    out['variant'] = out['variant'] or rest   # e.g. the background tag of Fig 11 (web/best)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--csv', default=None)
    a = ap.parse_args()
    rows = []
    walls = {}
    for rj in glob.glob(os.path.join(a.outdir, '**', 'logs', 'runs.jsonl'), recursive=True):
        for line in open(rj):
            try:
                d = json.loads(line)
                walls[(os.path.dirname(os.path.dirname(rj)), d['name'])] = d.get('wall_s')
            except ValueError:
                pass
    for p in sorted(glob.glob(os.path.join(a.outdir, '**', 'logs', '*.json'), recursive=True)):
        try:
            d = json.load(open(p))
        except ValueError:
            print('summarize: skipping unreadable/empty {}'.format(p))
            continue
        job = os.path.dirname(os.path.dirname(p))
        name = os.path.basename(p)[:-5]
        r = {'job': os.path.relpath(job, a.outdir), 'name': name}
        r.update(split_name(name))
        lat, dl, cf, bw, slo = (d.get(k, {}) for k in ('latency', 'deadline', 'coflow', 'min_bw', 'slo'))
        pf = d.get('per_flow', {})
        r.update({
            'avg_fct_us': lat.get('avg_fct_us', ''), 'avg_norm_fct': lat.get('avg_norm_fct', ''),
            'p99_fct_us': pf.get('latency', {}).get('p99_fct_us', ''),
            'deadline_miss_pct': dl.get('miss_rate_pct', ''), 'deadline_n': dl.get('n', ''),
            'avg_cct_us': cf.get('avg_cct_us', ''), 'avg_norm_cct': cf.get('avg_norm_cct', ''), 'coflow_n': cf.get('n', ''),
            'tail_min_bw': bw.get('tail_min_bw', ''), 'p95_bw': bw.get('p95_bw', ''),
            'frac_below_bw_target': bw.get('frac_below_target', ''),
            'slo_miss_pct': slo.get('miss_rate_pct', ''), 'slo_n': slo.get('n', ''),
            'be_avg_fct_us': pf.get('besteffort', {}).get('mean_fct_us', ''),
            'noted_flows': d.get('flows', {}).get('noted', ''),
            'wall_s': walls.get((job, name), ''),
        })
        rows.append(r)
    out = a.csv or os.path.join(a.outdir, 'summary.csv')
    with open(out, 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=COLS)
        w.writeheader()
        w.writerows(rows)
    print('wrote {} ({} runs)'.format(out, len(rows)))


if __name__ == '__main__':
    main()
