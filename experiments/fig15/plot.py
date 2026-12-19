#!/usr/bin/env python3
"""Figure 15 from an experiments/fig15 run.

Usage: plot.py OUTDIR [--paper-run DIR]
Panels: (a) workload drift (load, short %, coflow %) and DMart's average
market price per epoch; (b) deadline miss rate; (c) average normalized CCT;
(d) average normalized FCT of short flows. Solid = this run, dashed = the
paper's record (paper_run/drift_record_random.txt). Prints per-scheme means.
"""
import argparse
import csv
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'lib'))
import plotlib as pl  # noqa: E402
import parse_record as pr  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--paper-run', default=os.path.join(HERE, 'paper_run'))
    ap.add_argument('--trace', default=os.path.join(HERE, 'paper_run', 'workload_drift_trace_fig15.csv'))
    a = ap.parse_args()
    rows = pl.load_summary(a.outdir)
    mine = {}
    for r in rows:
        if r['scheme'] and r['epoch_i'] is not None:
            mine.setdefault(r['scheme'], {})[r['epoch_i']] = r
    paper = pr.parse(os.path.join(a.paper_run, 'drift_record_random.txt'))
    prices_paper = paper.pop('_avg_price', {})
    prices_mine = {}
    pf = os.path.join(a.outdir, 'dmart_fifo', 'logs', 'avg_price.txt')
    if os.path.exists(pf):
        prices_mine = {i + 1: float(x) for i, x in enumerate(open(pf).read().split())}

    # colours and draw order of the paper's Fig 15: pFabric light blue, Sincronia orange,
    # DMart (FIFO) black on top, each filled down to the axis
    FILL = [('pfabric', '#4DA3D9', 0.35), ('sincronia', '#F28C4B', 0.40), ('dmart_fifo', '#222222', 0.22)]
    fig, axes = pl.plt.subplots(1, 4, figsize=(13, 2.9))
    ax = axes[0]
    with open(a.trace) as f:
        tr = [row for row in csv.reader(f) if row]
    ep = [int(r[0]) for r in tr]
    ax.plot(ep, [100 * float(r[1]) for r in tr], color='#777777', lw=1, label='Load')
    ax.plot(ep, [100 * float(r[2]) for r in tr], color='#4477AA', ls='--', lw=1, label='Short flows')
    ax.plot(ep, [100 * float(r[4]) for r in tr], color='#228833', ls=':', lw=1.2, label='Coflows')
    ax.set_ylim(0, 100); ax.set_ylabel('Load / flow fraction (%)'); ax.set_xlabel('Epoch')
    ax2 = ax.twinx()
    if prices_mine:
        ax2.plot(sorted(prices_mine), [prices_mine[k] for k in sorted(prices_mine)], color='#8C5A32', lw=1.2, label='Price')
    if pl.PAPER_OVERLAY and prices_paper:
        ax2.plot(sorted(prices_paper), [prices_paper[k] for k in sorted(prices_paper)], color='#8C5A32', ls='--', lw=0.8, alpha=0.5)
    ax2.set_ylabel('Market price')
    h1, l1 = ax.get_legend_handles_labels(); h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, fontsize=5.5, loc='lower left', ncol=2, frameon=False)
    ax.set_title('(a) Workload and price', fontsize=9)
    for ax, metric, title, ylab, base in [(axes[1], 'deadline_miss_pct', '(b) Deadline misses', 'Deadline miss rate (%)', 0.0),
                                          (axes[2], 'avg_norm_cct', '(c) Coflow completion', 'Average normalized CCT', 1.0),
                                          (axes[3], 'avg_norm_fct', '(d) Flow completion', 'Average normalized FCT', 1.0)]:
        print('\n' + title[4:])
        for s, col, alpha in FILL:
            lab = pl.SCHEMES[s][0]
            m = {e: d[metric] for e, d in mine.get(s, {}).items() if d[metric] == d[metric]}
            p = {e: d[metric] for e, d in paper.get(s, {}).items() if metric in d}
            if m:
                xs = sorted(m); ys = [m[x] for x in xs]
                ax.fill_between(xs, base, ys, color=col, alpha=alpha, lw=0)
                ax.plot(xs, ys, '-', color=col, lw=1.2, label=lab)
            if pl.PAPER_OVERLAY and p:
                xs = sorted(p); ax.plot(xs, [p[x] for x in xs], '--', color=col, lw=0.8, alpha=0.6)
            if m or p:
                print('  {:<14s} mean this run {:>8s}   paper {:>8s}   (epochs {}/{})'.format(
                    lab, '%.3f' % np.mean(list(m.values())) if m else '-', '%.3f' % np.mean(list(p.values())) if p else '-', len(m), len(p)))
        ax.set_ylim(bottom=base); ax.set_title(title, fontsize=9); ax.set_xlabel('Epoch'); ax.set_ylabel(ylab)
    pl.top_legend(fig, axes[1:], ncol=3)
    pl.save(fig, a.outdir, 'fig15', top=0.88, note='solid, filled = this run; dashed = the paper\'s record of the same epoch')


if __name__ == '__main__':
    main()
