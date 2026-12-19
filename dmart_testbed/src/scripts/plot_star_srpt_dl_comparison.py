#!/usr/bin/env python3
"""Plot selected eight-server mixed-objective runs; add baselines to star/plot_runs.json."""
import argparse
import hashlib
import json
from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib
from srpt_dl_workload import summarize

BASE = Path(__file__).resolve().parent
from testbed_hosts import STAR_HOSTS
HOSTS = list(STAR_HOSTS)
COLORS = {'dmart': '#B45309', 'market': '#B45309', 'reno': '#777777', 'cubic': '#CC79A7', 'dctcp': '#4477AA'}
NAMES = {'dmart': 'DMart (FIFO)', 'market': 'DMart (FIFO)', 'reno': 'Reno', 'cubic': 'CUBIC', 'dctcp': 'DCTCP'}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', type=Path, default=BASE/'results/star/plot_runs.json')
    parser.add_argument('--show', action='store_true')
    args = parser.parse_args()
    if not args.show:
        matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib.lines import Line2D
    records, sources, workloads, seen = [], {}, {}, set()
    config = json.loads(args.config.read_text())
    aggregate = config.get('load_definition') == 'aggregate_divided_by_8'
    prefix = 'star_aggregate_srpt_dl' if aggregate else 'star_srpt_dl'
    timing_warnings = []
    for relative in config['runs']:
        run = (args.config.parent/relative).resolve()
        fcts, nd, met, starts, source = [], 0, 0, [], {}
        for host in HOSTS:
            directory = run/host
            m = json.loads((directory/'experiment_manifest.json').read_text())
            assert m['host'] == host and m['kind'] == 'star_all_to_all_poisson'
            assert np.isclose(m['sender_load'], m['load']/(8 if aggregate else 1)) and m['threads'] == 8
            assert np.isclose(m['aggregate_offered_gbps'],m['load']*50*(1 if aggregate else 8))
            assert m['deadline_clock_basis'] == 'connections_ready'
            assert m['generator_sha256'] == m['required_generator_sha256']
            assert json.loads((directory/'exit_status.json').read_text())['exit_code'] == 0
            trace_hash = hashlib.sha256((directory/'trace.csv').read_bytes()).hexdigest()
            assert trace_hash == m['trace_sha256'] == m['hosts'][host]['sha256']
            key = (m['load'], host)
            signature = (trace_hash, m['generator_sha256'], m['link_gbps'], m['threads'], m['deadline_clock_basis'])
            assert workloads.setdefault(key, signature) == signature, f'Unmatched workload/build: {run} {host}'
            summary, details = summarize(directory)
            assert summary['expected_flows'] == m['flows_per_sender'] and summary['failed_or_missing'] == 0
            fcts.extend(x['fct_us'] for x in details if x['objective'] == 'srpt')
            nd += summary['deadline_count']
            met += summary['deadlines_met']
            starts.append(m['start_ns'])
            source[host] = dict(manifest=m, summary=summary, flow_result_sha256=hashlib.sha256((directory/'flow_result.csv').read_bytes()).hexdigest())
        if len(set(starts)) != 1:
            assert config.get('allow_unverified_start_offsets',False), f'Mismatched scheduled starts: {run}'
            timing_warnings.append(f'{relative}: start timestamp range {(max(starts)-min(starts))/1e9:g}s; user reports simultaneous starts, clock offsets unverified')
        assert len({(s['manifest']['mode'], s['manifest']['load'], s['manifest']['seed']) for s in source.values()}) == 1
        mode, load = m['mode'], round(m['load']*100)
        assert (mode, load) not in seen, f'Duplicate mode/load: {mode} {load}'
        seen.add((mode, load))
        records.append(dict(mode=mode, load_percent=load, srpt_count=len(fcts), mean_fct_us=float(np.mean(fcts)), p99_fct_us=float(np.quantile(fcts, .99)), deadline_count=nd, deadline_missed=nd-met, deadline_missed_percent=100*(nd-met)/nd))
        sources[relative] = source
    df = pd.DataFrame(records).sort_values(['mode', 'load_percent'])
    out = BASE/'output/pdf'
    out.mkdir(parents=True, exist_ok=True)
    df.to_csv(out/(prefix+'_metrics.csv'), index=False)
    plt.rcParams.update({'font.family':'DejaVu Sans', 'font.size':9, 'axes.labelsize':9, 'legend.fontsize':7.5, 'xtick.labelsize':8.5, 'ytick.labelsize':8.5, 'pdf.fonttype':42, 'axes.spines.top':False, 'axes.spines.right':False, 'axes.linewidth':.6, 'lines.linewidth':1.25})
    fig, axes = plt.subplots(1, 2, figsize=(5.4, 2.65 if timing_warnings else 2.35))
    fig.subplots_adjust(left=.115, right=.985, bottom=.36 if timing_warnings else .29, top=.83, wspace=.38)
    modes = [m for m in ['reno','cubic','dctcp','dmart','market'] if m in set(df['mode'])]
    for mode in modes:
        d = df[df['mode'] == mode]
        for field, style, marker in [('mean_fct_us','-','o'), ('p99_fct_us','--','^')]:
            axes[0].plot(d.load_percent, d[field], color=COLORS[mode], ls=style, marker=marker, ms=3)
        axes[1].plot(d.load_percent, d.deadline_missed_percent, color=COLORS[mode], marker='o', ms=3)
    loads = sorted(set(df.load_percent))
    for ax in axes:
        ax.set(xlim=(min(loads)-3,max(loads)+3), xticks=loads, xlabel='Aggregate load / 50 Gbps (%)' if aggregate else 'Offered load per port (%)')
        ax.grid(axis='y', color='#dddddd', lw=.45)
        ax.set_axisbelow(True)
    axes[0].set_yscale('log')
    axes[0].set_ylabel('SRPT FCT (µs)')
    axes[0].set_ylim(df.mean_fct_us.min()*.65, df.p99_fct_us.max()*4)
    axes[0].legend(handles=[Line2D([0],[0],color='#444444',ls=s,marker=m,ms=3,label=l) for s,m,l in [('-','o','Mean'),('--','^','99th %tile')]],ncol=2,loc='upper left',frameon=False,handlelength=1.5,columnspacing=.8)
    axes[1].set_ylabel('Deadline misses (%)')
    axes[1].set_ylim(0, min(100, max(1, df.deadline_missed_percent.max()*1.25)))
    fig.legend(handles=[Line2D([0],[0],color=COLORS[m],label=NAMES[m]) for m in modes], ncol=len(modes), loc='upper center', frameon=False, fontsize=9)
    for ax, label in zip(axes, ['(a) Mean and 99th %tile FCT','(b) Deadline misses']):
        pos = ax.get_position()
        fig.text((pos.x0+pos.x1)/2, .15 if timing_warnings else .035, label, ha='center', fontsize=9)
    if timing_warnings:
        fig.text(.5,.035,'Archived runs: cross-host start-time alignment unverified.',ha='center',fontsize=7,color='#555555')
    fig.savefig(out/(prefix+'_comparison.pdf'))
    fig.savefig(out/(prefix+'_comparison.png'), dpi=240)
    (out/(prefix+'_comparison.json')).write_text(json.dumps(dict(runs=sources, fct='Pooled latency-flow FCT including setup; linear-interpolated p99. Deadline flows excluded.', deadlines='Misses / actual deadline-flow count across eight senders; deadline measured from connections ready plus serialization and 1–10ms slack.', load=('Aggregate traffic divided by 50Gbps; each sender offers load*50Gbps/8.' if aggregate else 'Expected utilization per 50Gbps port, not aggregate divided by one link.'), timing_warnings=timing_warnings, limitations=['One run per load; no confidence intervals.','Matching scheduled start timestamps do not independently verify cross-host clock synchronization.']), indent=2))
    print(df.to_string(index=False))
    print(out/(prefix+'_comparison.pdf'))
    if args.show:
        plt.show()

if __name__ == '__main__':
    main()
