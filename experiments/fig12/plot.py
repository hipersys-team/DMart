#!/usr/bin/env python3
"""Plot Figure 12 (single-policy SRPT benchmark) from an experiment output dir.

Usage: python3 plot.py OUTDIR [--paper paper_data/fig12_single_srpt.csv]

Left panel: normalized average FCT vs load; right panel: average FCT (us).
Solid lines = your runs (OUTDIR/summary.csv); dashed grey = values plotted
in the paper (paper_data/), for a side-by-side tolerance check. Also prints a
table of your values next to the paper's.
"""
import argparse
import csv
import os
import sys

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
# the paper's legend order; marker shapes as in the paper (FIFO filled circle, Prio hollow
# circle, NewReno triangle, DCTCP diamond, pFabric dashed squares, Homa dotted, NDP solid)
SCHEMES = [('dmart_fifo', 'DMart (FIFO)', '#B45309', dict(marker='o', ms=3.5, ls='-')),
           ('dmart_prio', 'DMart (Prio)', '#F59E0B', dict(marker='o', ms=3.5, ls='-', mfc='white')),
           ('reno', 'TCP-NewReno', '#777777', dict(marker='^', ms=3.5, ls='-')),
           ('dctcp', 'DCTCP', '#4477AA', dict(marker='D', ms=3, ls='-')),
           ('pfabric', 'pFabric', '#AA3377', dict(marker='s', ms=3, ls='--')),
           ('homa', 'Homa', '#228833', dict(marker='o', ms=2.5, ls=':')),
           ('ndp', 'NDP', '#8C5A32', dict(marker='o', ms=2.5, ls='-'))]


def load_summary(outdir):
    rows = {}
    with open(os.path.join(outdir, 'summary.csv')) as f:
        for r in csv.DictReader(f):
            if r['variant']:          # skip warm-up runs
                continue
            if not r['avg_fct_us']:
                continue
            rows[(r['scheme'], float(r['load']))] = (float(r['avg_norm_fct']), float(r['avg_fct_us']))
    return rows


def load_paper(path):
    out = {}
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for r in csv.DictReader(f):
            out.setdefault(r['scheme'], {}).setdefault(r['metric'], {})[float(r['load'])] = float(r['value'])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--paper', default=os.path.join(ROOT, 'paper_data', 'fig12_single_srpt.csv'))
    a = ap.parse_args()
    mine = load_summary(a.outdir)
    paper = load_paper(a.paper)
    loads = sorted({l for (_, l) in mine})
    fig, axes = plt.subplots(1, 2, figsize=(8, 3))
    print('{:<14s} {:>5s} {:>12s} {:>12s} {:>12s} {:>12s}'.format('scheme', 'load', 'normFCT', 'paper', 'avgFCT(us)', 'paper'))
    for key, label, color, st in SCHEMES:
        xs = [l for l in loads if (key, l) in mine]
        if xs:
            axes[0].plot(xs, [mine[(key, l)][0] for l in xs], color=color, lw=1.1, label=label, **st)
            axes[1].plot(xs, [mine[(key, l)][1] for l in xs], color=color, lw=1.1, label=label, **st)
        pp = paper.get(label, {})
        pn, pa = pp.get('Normalized average FCT', {}), pp.get('Average FCT (µs)', {})
        if pn and os.environ.get('DMART_PLOT_PAPER', '0') == '1':
            axes[0].plot(sorted(pn), [pn[l] for l in sorted(pn)], ls=(0, (2, 2)), color=color, alpha=0.4, lw=0.8)
        if pa and os.environ.get('DMART_PLOT_PAPER', '0') == '1':
            axes[1].plot(sorted(pa), [pa[l] for l in sorted(pa)], ls=(0, (2, 2)), color=color, alpha=0.4, lw=0.8)
        for l in xs:
            print('{:<14s} {:>5.2f} {:>12.3f} {:>12s} {:>12.1f} {:>12s}'.format(
                label, l, mine[(key, l)][0], '{:.3f}'.format(pn[l]) if l in pn else '-',
                mine[(key, l)][1], '{:.1f}'.format(pa[l]) if l in pa else '-'))
    axes[0].set_xlabel('Load'); axes[0].set_ylabel('Normalized avg. FCT')
    axes[1].set_xlabel('Load'); axes[1].set_ylabel('Average FCT (us)')
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc='upper center', ncol=7, fontsize=7, frameon=False, handlelength=1.8, columnspacing=1.2)
    if os.environ.get('DMART_PLOT_PAPER', '0') == '1':
        fig.text(0.5, 0.005, 'solid = this run; dashed = values plotted in the paper', ha='center', va='bottom', fontsize=6, color='#666666')
    fig.tight_layout(rect=[0, 0.03, 1, 0.9])
    out = os.path.join(a.outdir, 'fig12.pdf')
    fig.savefig(out); fig.savefig(out[:-4] + '.png', dpi=150)
    print('wrote', out)


if __name__ == '__main__':
    sys.exit(main())
