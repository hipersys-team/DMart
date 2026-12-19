#!/usr/bin/env python3
"""Figure 10 and appendix Figure 20 from an experiments/fig10 run.

Usage: plot.py OUTDIR [OUTDIR ...] [--paper-run DIR]

Several OUTDIRs may be given (the reference runs put the two DMart chains and
the baselines on different machines); their summary.csv files are merged.

Fig 10 (fig10_cdfs.pdf), same panels as the paper:
  (a) the workload trace: load and the short-flow, deadline, coflow and
      min-bandwidth fractions per epoch (bursts and hotspots marked on top);
  (b)-(e) CDFs over epochs of deadline misses, average CCT and average FCT,
      each normalized to DCTCP in the same epoch, and of the min-bandwidth
      shortfall max(0, 0.1 - b)/0.1, b = 95th-percentile per-flow bandwidth.
Fig 20 (fig20_series.pdf), same layout as the paper's appendix figure:
  the raw per-epoch series of the four metrics, DMart vs Homa and NDP in the
  top row and DMart vs pFabric and Sincronia in the bottom row, with the 10%
  bandwidth target drawn in the last column.
Dashed/pale lines are the paper's own per-epoch records
(paper_run/drift_runs_*.txt, parsed with lib/parse_record.py) so epochs can be
compared one by one. A table of medians is printed.
"""
import argparse
import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'lib'))
import plotlib as pl  # noqa: E402
import parse_record as pr  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
RECORDS = ['drift_runs_mart.txt', 'drift_runs_pmart.txt', 'drift_runs_homandp.txt', 'drift_runs_dctcp.txt', 'drift_runs_pfabsinc.txt']
TRACE = os.path.join(HERE, 'paper_run', 'workload_drift_trace_43epochs.csv')   # seed,load,sh,dl,cl,fl,sl,burst,hotspot
# (metric column, title, normalized to DCTCP?)
METRICS = [('deadline_miss_pct', 'Deadline misses', True), ('avg_norm_cct', 'Average CCT', True),
           ('avg_norm_fct', 'Average FCT', True), ('p95_bw', 'BW shortfall', False)]
SERIES_LABELS = ['Deadline misses (%)', 'Avg. CCT (norm. to DCTCP)', 'Avg. FCT (norm. to DCTCP)', '95th %tile bandwidth (%)']
ROWS = [['dmart_fifo', 'dmart_prio', 'homa', 'ndp'], ['dmart_fifo', 'dmart_prio', 'pfabric', 'sincronia']]


def paper_series(paper_dir):
    out = {}
    for f in RECORDS:
        p = os.path.join(paper_dir, f)
        if os.path.exists(p):
            for k, v in pr.parse(p).items():
                if k.startswith('_'):
                    continue
                out.setdefault(k, {}).update(v)
    return out


def load_rows(outdirs):
    rows = []
    for d in outdirs:
        if not os.path.exists(os.path.join(d, 'summary.csv')):
            subprocess.run([sys.executable, os.path.join(HERE, '..', 'lib', 'summarize.py'), d], check=False)
        rows += pl.load_summary(d)
    return rows


def mine_series(rows):
    out = {}
    for r in rows:
        if r['scheme'] and r['epoch_i'] is not None:
            out.setdefault(r['scheme'], {})[r['epoch_i']] = r
    return out


def metric_of(series, scheme, metric):
    return {e: d[metric] for e, d in series.get(scheme, {}).items() if metric in d and d[metric] == d[metric]}


def normalized(series, scheme, metric, to_dctcp):
    m = metric_of(series, scheme, metric)
    if metric == 'p95_bw':
        return {e: max(0.0, 0.1 - v) / 0.1 for e, v in m.items()}
    if not to_dctcp:
        return m
    ref = metric_of(series, 'dctcp', metric)
    return {e: v / ref[e] for e, v in m.items() if e in ref and ref[e] > 0}


def cdf(ax, vals, **kw):
    vals = sorted(v for v in vals if v == v)
    if vals:
        ax.plot(vals, np.arange(1, len(vals) + 1) / len(vals), drawstyle='steps-post', **kw)


def style(scheme):
    lab, col = pl.SCHEMES.get(scheme, (scheme, None))
    return dict(label=lab, color=col, lw=1.6 if scheme.startswith('dmart') else 1.0,
                ls=':' if scheme == 'dmart_fifo' else '-')


# the paper's appendix Figure 20 draws both DMart variants in black (FIFO dotted, Prio solid),
# Sincronia in grey, and fills lightly under every curve
COLORS20 = {'dmart_fifo': '#111111', 'dmart_prio': '#111111', 'homa': '#228833', 'ndp': '#8C5A32',
            'pfabric': '#AA3377', 'sincronia': '#9E9E9E'}


def style20(scheme):
    st = style(scheme)
    st['color'] = COLORS20.get(scheme, st['color'])
    st['lw'] = 1.4 if scheme.startswith('dmart') else 1.0
    return st


def plot_workload(ax):
    if not os.path.exists(TRACE):
        ax.set_title('workload trace not found', fontsize=8)
        return
    t = np.loadtxt(TRACE, delimiter=',')
    ep = np.arange(1, len(t) + 1)
    for col, lab, c, ls in [(1, 'Load', '#777777', '-'), (2, 'Short flows', '#4477AA', '--'), (3, 'Deadline', '#AA3377', '-.'),
                            (4, 'Coflows', '#228833', ':'), (5, 'Min-bandwidth', '#B45309', (0, (3, 1, 1, 1)))]:
        ax.plot(ep, 100 * t[:, col], color=c, ls=ls, lw=1, label=lab)
    for col, h, c in [(7, 1.0, '#777777'), (8, 1.05, '#B45309')]:   # burst / hotspot marks above the axes
        m = t[:, col] == 1
        ax.plot(ep[m], np.full(m.sum(), h), '|', color=c, ms=5, transform=ax.get_xaxis_transform(), clip_on=False)
    ax.set_xlim(1, len(t)); ax.set_ylim(0, 100); ax.set_xlabel('Epoch'); ax.set_ylabel('Load / flow fraction (%)')
    ax.set_title('(a) Workload (| = burst, hotspot)', fontsize=9); ax.legend(fontsize=6, ncol=2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdirs', nargs='+')
    ap.add_argument('--paper-run', default=os.path.join(HERE, 'paper_run'))
    a = ap.parse_args()
    outdir = a.outdirs[0]
    mine = mine_series(load_rows(a.outdirs))
    paper = paper_series(a.paper_run)
    schemes = [s for s in pl.ORDER if s in mine or s in paper]

    # Fig 10: (a) workload, (b)-(e) CDFs across epochs
    fig, axes = pl.plt.subplots(1, 5, figsize=(16, 2.9))
    plot_workload(axes[0])
    for i, (ax, (metric, title, norm)) in enumerate(zip(axes[1:], METRICS)):
        for s in schemes:
            if norm and s == 'dctcp':
                continue
            st = style(s)
            cdf(ax, normalized(mine, s, metric, norm).values(), **st)
            if pl.PAPER_OVERLAY:
                cdf(ax, normalized(paper, s, metric, norm).values(), color=st['color'], ls='--', lw=0.8, alpha=0.4)
        ax.set_title('(%s) %s%s' % ('bcde'[i], title, ' (norm. to DCTCP)' if norm else ''), fontsize=9)
        ax.set_ylabel('CDF over epochs'); ax.set_ylim(0, 1)
    pl.top_legend(fig, axes[1], ncol=6)
    pl.save(fig, outdir, 'fig10_cdfs', top=0.9, note='solid = this run; dashed = the paper\'s record')

    # Fig 20: raw per-epoch series, two rows as in the paper's appendix figure
    fig, axes = pl.plt.subplots(2, 4, figsize=(14, 5.2), sharex=True)
    for r, group in enumerate(ROWS):
        for i, (metric, _, norm) in enumerate(METRICS):
            ax = axes[r, i]
            for s in group:
                st = style20(s)
                for series, kw in ((mine, st),) + (((paper, dict(color=st['color'], ls='--', lw=0.7, alpha=0.4)),) if pl.PAPER_OVERLAY else ()):
                    m = normalized(series, s, metric, norm) if i in (1, 2) else metric_of(series, s, metric)
                    if m:
                        xs = sorted(m); ys = [m[x] * (100 if metric == 'p95_bw' else 1) for x in xs]
                        if series is mine and not s.startswith('dmart'):
                            ax.fill_between(xs, ys, color=st['color'], alpha=0.12, lw=0)
                        ax.plot(xs, ys, **kw)
            if metric == 'p95_bw':
                ax.axhline(10, color='#4477AA', lw=0.9, ls=(0, (3, 2)), label='10% target')
            if r == 0:
                ax.set_title(SERIES_LABELS[i], fontsize=9)
            else:
                ax.set_xlabel('Epoch')
            ax.set_ylabel(SERIES_LABELS[i], fontsize=8)
            ax.grid(axis='y', color='#e5e5e5', lw=0.4)
    pl.top_legend(fig, [axes[0, 0], axes[1, 0], axes[0, 3]], ncol=7)
    pl.save(fig, outdir, 'fig20_series', top=0.93, note='solid = this run; dashed = the paper\'s record of the same epoch')

    # table of medians
    print('\nMedian over epochs (this run / paper record)')
    print('{:<14s}'.format('scheme') + ''.join('{:>22s}'.format(t) for _, t, _ in METRICS))
    for s in schemes:
        cells = []
        for metric, _, norm in METRICS:
            x = list(normalized(mine, s, metric, norm).values()); y = list(normalized(paper, s, metric, norm).values())
            cells.append('{:>9s} /{:<10s}'.format('%.3f' % np.median(x) if x else '-', '%.3f' % np.median(y) if y else '-'))
        print('{:<14s}'.format(pl.SCHEMES.get(s, (s,))[0]) + ''.join(cells))
    n_e = {s: len(mine.get(s, {})) for s in schemes}
    print('epochs available in this run:', n_e)


if __name__ == '__main__':
    main()
