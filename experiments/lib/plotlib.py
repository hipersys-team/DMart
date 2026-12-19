"""Small shared helpers for the experiments/fig*/plot.py scripts."""
import csv
import os

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt  # noqa: E402,F401

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# The paper's own values are NOT drawn into the figures by default; the printed
# compare_to_paper table carries the comparison. Set DMART_PLOT_PAPER=1 to overlay
# them (dashed lines / short black marks) when checking a run against the paper.
PAPER_OVERLAY = os.environ.get('DMART_PLOT_PAPER', '0') == '1'
PAPER = os.path.join(ROOT, 'paper_data')

# scheme key used by the runners -> (paper legend label, colour)
SCHEMES = {
    'dmart_prio': ('DMart (Prio)', '#F59E0B'), 'dmart_fifo': ('DMart (FIFO)', '#B45309'),
    'reno': ('TCP-NewReno', '#777777'), 'dctcp': ('DCTCP', '#4477AA'), 'd2tcp': ('D2TCP', '#88CCEE'),
    'pfabric': ('pFabric', '#AA3377'), 'pq': ('PQ (8 levels)', '#CC6677'), 'homa': ('Homa', '#228833'),
    'ndp': ('NDP', '#8C5A32'), 'sincronia': ('Sincronia', '#7561A8'), 'xpass': ('ExpressPass', '#44AA99'),
}
ORDER = ['dmart_prio', 'dmart_fifo', 'reno', 'dctcp', 'd2tcp', 'pfabric', 'pq', 'homa', 'ndp', 'sincronia', 'xpass']
# Legend order and marker shapes of the paper's line charts (Figs 12 and 14):
# DMart (FIFO) filled circle, DMart (Prio) hollow circle, TCP-NewReno triangle,
# DCTCP diamond, pFabric dashed with squares, Homa dotted, NDP solid.
LINE_ORDER = ['dmart_fifo', 'dmart_prio', 'reno', 'dctcp', 'pfabric', 'homa', 'ndp', 'd2tcp', 'pq', 'sincronia', 'xpass']
LINE_STYLE = {
    'dmart_fifo': dict(marker='o', ms=3.5, ls='-'), 'dmart_prio': dict(marker='o', ms=3.5, ls='-', mfc='white'),
    'reno': dict(marker='^', ms=3.5, ls='-'), 'dctcp': dict(marker='D', ms=3, ls='-'),
    'pfabric': dict(marker='s', ms=3, ls='--'), 'homa': dict(marker='o', ms=2.5, ls=':'), 'ndp': dict(marker='o', ms=2.5, ls='-'),
}


def fnum(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return float('nan')


def load_summary(outdir, keep_warmups=False):
    """summary.csv -> list of dict rows (numbers converted), measured runs only."""
    rows = []
    with open(os.path.join(outdir, 'summary.csv')) as f:
        for r in csv.DictReader(f):
            if not keep_warmups and r['variant'].startswith('warm'):
                continue
            for k in ('avg_fct_us', 'avg_norm_fct', 'p99_fct_us', 'deadline_miss_pct', 'avg_cct_us',
                      'avg_norm_cct', 'tail_min_bw', 'p95_bw', 'frac_below_bw_target', 'slo_miss_pct',
                      'be_avg_fct_us'):
                r[k] = fnum(r.get(k, ""))
            r['load_f'] = fnum(r['load'])
            r['epoch_i'] = int(r['epoch']) if r['epoch'] else None
            rows.append(r)
    return rows


def by_scheme_load(rows, metric):
    out = {}
    for r in rows:
        if r['scheme'] and r['load'] and r[metric] == r[metric]:
            out.setdefault(r['scheme'], {})[r['load_f']] = r[metric]
    return out


def by_scheme_epoch(rows, metric):
    out = {}
    for r in rows:
        if r['scheme'] and r['epoch_i'] is not None and r[metric] == r[metric]:
            out.setdefault(r['scheme'], {})[r['epoch_i']] = r[metric]
    return out


def load_paper_long(path):
    """paper_data CSV with columns mix,metric,scheme,load,value -> {(mix,metric,label): {load: value}}"""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for r in csv.DictReader(f):
            out.setdefault((r['mix'], r['metric'], r['scheme']), {})[float(r['load'])] = float(r['value'])
    return out


def plot_lines(ax, series, label_of=lambda k: SCHEMES.get(k, (k, None))[0], dashed=None):
    """series: {scheme_key: {x: y}} drawn in the paper's legend order with the paper's
    markers; dashed: same shape, drawn faint and thin (the paper's own values)."""
    for key in LINE_ORDER:
        lab, col = SCHEMES.get(key, (key, None))
        if key in series:
            xs = sorted(series[key])
            st = dict(LINE_STYLE.get(key, dict(marker='o', ms=3, ls='-')))
            ax.plot(xs, [series[key][x] for x in xs], color=col, lw=1.1, label=lab, **st)
        if PAPER_OVERLAY and dashed and key in dashed:
            xs = sorted(dashed[key])
            ax.plot(xs, [dashed[key][x] for x in xs], ls=(0, (2, 2)), lw=0.8, alpha=0.4, color=col)


def paper_series(paper, mix, metric):
    """Re-key a paper table by scheme key instead of legend label."""
    label_to_key = {v[0]: k for k, v in SCHEMES.items()}
    out = {}
    for (m, met, lab), d in paper.items():
        if m == mix and met == metric and lab in label_to_key:
            out[label_to_key[lab]] = d
    return out


def print_table(title, mine, paper, fmt='{:.3f}'):
    print('\n' + title)
    loads = sorted({x for d in mine.values() for x in d} | {x for d in paper.values() for x in d})
    print('{:<14s}'.format('scheme') + ''.join('{:>16s}'.format('%.2f' % l) for l in loads))
    for key in ORDER:
        if key not in mine and key not in paper:
            continue
        cells = []
        for l in loads:
            a = mine.get(key, {}).get(l)
            b = paper.get(key, {}).get(l)
            cells.append('{:>7s}/{:<8s}'.format(fmt.format(a) if a is not None else '-', fmt.format(b) if b is not None else '-'))
        print('{:<14s}'.format(SCHEMES.get(key, (key,))[0]) + ''.join(cells))
    print('(this run / paper)')


def top_legend(fig, axes, ncol=None, fontsize=7, **kw):
    """One legend row above all panels (the paper's layout), without duplicates."""
    handles, labels = [], []
    for ax in (axes if hasattr(axes, '__iter__') else [axes]):
        for h, l in zip(*ax.get_legend_handles_labels()):
            if l not in labels:
                handles.append(h); labels.append(l)
    fig.legend(handles, labels, loc='upper center', ncol=ncol or len(labels), fontsize=fontsize,
               frameon=False, handlelength=1.8, columnspacing=1.2, **kw)


def save(fig, outdir, name, top=None, note=None):
    """Write NAME.pdf and NAME.png; top < 1 leaves room for a top_legend row;
    note is a small grey line under the panels (e.g. how the paper's values are drawn)."""
    p = os.path.join(outdir, name + '.pdf')
    if note and not PAPER_OVERLAY:
        note = None          # the notes explain the paper overlay; nothing to explain without it
    if note:
        fig.text(0.5, 0.005, note, ha='center', va='bottom', fontsize=6, color='#666666')
    fig.tight_layout(rect=[0, 0.03 if note else 0, 1, top or 1])
    fig.savefig(p); fig.savefig(p[:-4] + '.png', dpi=150)
    print('wrote', p)
