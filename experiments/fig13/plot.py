#!/usr/bin/env python3
"""Figure 13: average CCT (us) and normalized CCT vs load for the coflow benchmark,
drawn as grouped bars like the paper (Sincronia, DMart (FIFO), pFabric, DCTCP).
A short black line across a bar marks the value the paper plotted.
Usage: plot.py OUTDIR"""
import math
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'lib'))
import plotlib as pl  # noqa: E402

ORDER = ['sincronia', 'dmart_fifo', 'pfabric', 'dctcp']
COLORS = dict(pl.SCHEMES)
COLORS['sincronia'] = ('Sincronia', '#9E9E9E')      # the paper's Fig 13 colours: grey, orange, pink, blue
COLORS['dmart_fifo'] = ('DMart (FIFO)', '#F0892A')
COLORS['pfabric'] = ('pFabric', '#C8559B')
COLORS['dctcp'] = ('DCTCP', '#4FA3D8')

outdir = sys.argv[1]
rows = pl.load_summary(outdir)
paper = pl.load_paper_long(os.path.join(pl.PAPER, 'fig13_single_coflow.csv'))
fig, axes = pl.plt.subplots(1, 2, figsize=(7, 3))
for ax, metric, pmetric, ylab in [(axes[0], 'avg_cct_us', 'Average CCT (µs)', 'Average CCT (us)'),
                                  (axes[1], 'avg_norm_cct', 'Normalized average CCT', 'Normalized avg. CCT')]:
    mine = pl.by_scheme_load(rows, metric)
    pap = pl.paper_series(paper, 'Coflow', pmetric)
    loads = sorted({l for d in list(mine.values()) + list(pap.values()) for l in d})
    keys = [k for k in ORDER if k in mine or k in pap]
    w = 0.8 / max(1, len(keys))
    for j, k in enumerate(keys):
        lab, col = COLORS.get(k, (k, None))
        xs = [i + (j - (len(keys) - 1) / 2) * w for i in range(len(loads))]
        ys = [mine.get(k, {}).get(l, math.nan) for l in loads]
        ax.bar(xs, ys, width=w * 0.92, color=col, label=lab)
        for x, l in zip(xs, loads):
            if pl.PAPER_OVERLAY and l in pap.get(k, {}):
                ax.plot([x - w * 0.46, x + w * 0.46], [pap[k][l]] * 2, 'k-', lw=1.1)
    ax.set_xticks(range(len(loads))); ax.set_xticklabels(['%.1f' % l for l in loads])
    ax.set_xlabel('Load'); ax.set_ylabel(ylab)
    pl.print_table('Fig 13 ' + pmetric, mine, pap, fmt='{:.1f}' if 'us' in ylab else '{:.3f}')
pl.top_legend(fig, axes, ncol=4)
pl.save(fig, outdir, 'fig13', top=0.9, note='short black line = value plotted in the paper')
