#!/usr/bin/env python3
"""Figure 14: deadline miss rate and normalized avg FCT vs load, hetero and homo mixes.
Usage: plot.py OUTDIR   (solid = this run, dashed = paper values from paper_data/)"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'lib'))
import plotlib as pl  # noqa: E402

outdir = sys.argv[1]
rows = pl.load_summary(outdir)
paper = pl.load_paper_long(os.path.join(pl.PAPER, 'fig14_mixed_objectives.csv'))
mixes = [('hetero', 'Heterogeneous'), ('homo', 'Homogeneous')]
fig, axes = pl.plt.subplots(1, 4, figsize=(13, 3))
i = 0
for mix, pmix in mixes:
    mrows = [r for r in rows if r['job'].startswith(mix)]
    for metric, pmetric, ylab in [('deadline_miss_pct', 'Deadline miss rate (%)', 'Deadline miss rate (%)'),
                                  ('avg_norm_fct', 'Normalized average FCT', 'Normalized avg. FCT')]:
        mine = pl.by_scheme_load(mrows, metric)
        pap = pl.paper_series(paper, pmix, pmetric)
        pl.plot_lines(axes[i], mine, dashed=pap)
        axes[i].set_title('{} mix'.format(pmix), fontsize=9); axes[i].set_xlabel('Load'); axes[i].set_ylabel(ylab)
        pl.print_table('Fig 14 {} / {}'.format(pmix, pmetric), mine, pap)
        if metric == 'avg_norm_fct':
            # one stalled flow can blow up a baseline's mean (seen for TCP-NewReno); keep the
            # axis readable and say what was clipped
            top = max([v for ser in list(mine.values()) + list(pap.values()) for v in ser.values()] or [0])
            if top > 3:
                axes[i].set_ylim(0.95, 2.6)
                off = ['{} {:.1f}'.format(pl.SCHEMES.get(s, (s,))[0], max(ser.values())) for s, ser in mine.items() if max(ser.values()) > 2.6]
                axes[i].text(0.02, 0.97, 'off scale: ' + ', '.join(off), transform=axes[i].transAxes, va='top', fontsize=6)
        i += 1
pl.top_legend(fig, axes[0], ncol=7)
pl.save(fig, outdir, 'fig14', top=0.9, note='solid = this run; dashed = values plotted in the paper')
