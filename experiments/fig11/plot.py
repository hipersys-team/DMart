#!/usr/bin/env python3
"""Figure 11: SLO miss rate (%) per scheme for the web-RPC and best-effort backgrounds.

Usage: plot.py OUTDIR [OUTDIR2 ...]
With several OUTDIRs (e.g. out out_seed27 out_seed28, one run.sh invocation each
with a different --seed) the bars show the mean over the runs and the table
prints mean and min-max, so that run-to-run spread is visible.

The paper quotes ratios rather than absolute values (the figure was a PowerPoint
chart): DMart (Prio) misses 1.8x / 2.2x fewer SLOs than pFabric / Homa with the
web-RPC background and 2.7x / 3x fewer with the best-effort background. Those
ratios are printed next to ours. If paper_data/fig11_slo_miss.csv exists
(columns background,scheme,value) its bar heights are drawn as dashed lines.
"""
import csv
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'lib'))
import plotlib as pl  # noqa: E402

PAPER_RATIOS = {'web': {'pfabric': 1.8, 'homa': 2.2}, 'best': {'pfabric': 2.7, 'homa': 3.0}}

outdirs = sys.argv[1:] or ['out']
rows = []
for d in outdirs:
    for r in pl.load_summary(d):
        r['outdir'] = d
        rows.append(r)
bgs = [('web', 'Latency / short web RPC background'), ('best', 'Best-effort storage background')]
paper = {}
pp = os.path.join(pl.PAPER, 'fig11_slo_miss.csv')
if os.path.exists(pp):
    with open(pp) as f:
        for r in csv.DictReader(f):
            paper[(r['background'], r['scheme'])] = float(r['value'])


def stats(vals):
    vals = [v for v in vals if v == v]
    if not vals:
        return float('nan'), float('nan'), float('nan')
    return sum(vals) / len(vals), min(vals), max(vals)


ORDER = ['dmart_prio', 'dmart_fifo', 'pfabric', 'homa', 'ndp', 'dctcp', 'd2tcp', 'reno']   # the paper's bar order
GROUPS = [('web', 'Latency / short web RPC'), ('best', 'Best-effort storage')]
fig, ax = pl.plt.subplots(figsize=(7.5, 3.2))
for gi, (bg, title) in enumerate(GROUPS):
    per = {}
    for r in rows:
        if r['job'] == bg and r['scheme']:
            per.setdefault(r['scheme'], []).append(r)
    keys = [k for k in ORDER if k in per]
    if not keys:
        continue
    miss = {k: stats([r['slo_miss_pct'] for r in per[k]]) for k in keys}
    # background FCT: latency flows for the web background, best-effort flows otherwise
    fct_col = 'avg_fct_us' if bg == 'web' else 'be_avg_fct_us'
    fct = {k: stats([r.get(fct_col, float('nan')) for r in per[k]])[0] for k in keys}
    w = 0.8 / len(keys)
    for j, k in enumerate(keys):
        x = gi + (j - (len(keys) - 1) / 2) * w
        lab, col = pl.SCHEMES[k]
        ax.bar(x, miss[k][0], width=w * 0.92, color=col, label=lab if gi == 0 else None)
        top = miss[k][0]
        if len(outdirs) > 1:
            ax.errorbar(x, miss[k][0], yerr=[[miss[k][0] - miss[k][1]], [miss[k][2] - miss[k][0]]],
                        fmt='none', ecolor='k', capsize=2, lw=0.8)
            top = miss[k][2]
        if pl.PAPER_OVERLAY and (bg, lab) in paper:
            ax.plot([x - w * 0.46, x + w * 0.46], [paper[(bg, lab)]] * 2, 'k-', lw=1.1)
        # the paper annotates how many times more SLOs the main baselines miss than DMart (Prio)
        if k in ('pfabric', 'homa', 'ndp') and miss.get('dmart_prio', (0,))[0] > 0:
            ax.text(x, top + 1.2, '%.1fx' % (miss[k][0] / miss['dmart_prio'][0]), ha='center', va='bottom', fontsize=6)
    n = max(len(per[k]) for k in keys)
    print('\nFig 11 {} ({} run{} per scheme)'.format(title, n, '' if n == 1 else 's'))
    for k in keys:
        m, lo, hi = miss[k]
        spread = '' if n == 1 else '  [{:.1f} - {:.1f}]'.format(lo, hi)
        print('  {:<14s} SLO miss {:6.2f}%{}   bg avg FCT {:8.1f} us{}'.format(
            pl.SCHEMES[k][0], m, spread, fct[k],
            '   paper {}'.format(paper[(bg, pl.SCHEMES[k][0])]) if (bg, pl.SCHEMES[k][0]) in paper else ''))
    for dm in ('dmart_prio', 'dmart_fifo'):
        if dm not in miss:
            continue
        parts = []
        for b in ('pfabric', 'homa'):
            if b in miss and miss[dm][0] > 0:
                parts.append('{:.1f}x fewer than {}{}'.format(
                    miss[b][0] / miss[dm][0], pl.SCHEMES[b][0],
                    ' (paper {:.1f}x)'.format(PAPER_RATIOS[bg][b]) if dm == 'dmart_prio' else ''))
        if parts:
            print('  {}: {}'.format(pl.SCHEMES[dm][0], '; '.join(parts)))
ax.set_xticks(range(len(GROUPS))); ax.set_xticklabels([t for _, t in GROUPS], fontweight='bold', fontsize=9)
ax.set_ylabel('% SLO missed'); ax.set_ylim(0, ax.get_ylim()[1] * 1.08)
pl.top_legend(fig, ax, ncol=4)
pl.save(fig, outdirs[0], 'fig11', top=0.86, note='black line = paper value where known')
