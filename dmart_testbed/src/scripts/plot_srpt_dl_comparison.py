#!/usr/bin/env python3
"""Mixed SRPT/deadline comparison. From experiment/: python3 plot_srpt_dl_comparison.py
Displays live by default, and saves PDF, PNG, metrics and provenance.
"""
import argparse,hashlib,json
from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib
from srpt_dl_workload import summarize
from testbed_hosts import SENDERS

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--save-only',action='store_true');p.add_argument('--show',action='store_true',help='Live display (default)')
 p.add_argument('--results',type=Path,default=Path(__file__).resolve().parent/'results')
 a=p.parse_args()
 if a.save_only:matplotlib.use('Agg')
 import matplotlib.pyplot as plt
 from matplotlib.lines import Line2D
 out=Path(__file__).resolve().parent/'output/pdf';out.mkdir(parents=True,exist_ok=True)
 metrics=[];sources={};missing=[];traces={}
 for load in [30,50,70]:
  for mode in ['reno','cubic','dctcp','dmart']:
   run=a.results/f'srpt_dl-1000-load{load}-slack1-10ms-{mode}'
   if not run.is_dir():missing.append(f'{mode} {load}%');continue
   if any(not (run/h/'flow_result.csv').exists() or (run/h/'flow_result.csv').stat().st_size==0 for h in SENDERS):
    missing.append(f'{mode} {load}% (empty/incomplete results)');continue
   fs=[];met=nd=0;manifests=[];source={}
   for host in SENDERS:
    d=run/host;m=json.loads((d/'experiment_manifest.json').read_text());manifests.append(m)
    assert m['mode']==mode and m['load']==load/100 and m['threads']==8
    assert m['objective_mix']=='srpt_dl' and m['deadline_clock_basis']=='connections_ready'
    assert m['slack_min_us']==1000 and m['slack_max_us']==10000
    if (d/'exit_status.json').exists():assert json.loads((d/'exit_status.json').read_text())['exit_code']==0
    summary,details=summarize(d)
    assert summary['expected_flows']==1000 and summary['failed_or_missing']==0
    assert summary['srpt_count']==500 and summary['deadline_count']==500
    fs.extend(x['fct_us'] for x in details if x['objective']=='srpt')
    met+=summary['deadlines_met'];nd+=summary['deadline_count']
    trace=(d/'trace.csv').read_bytes();key=(load,host)
    if key in traces:assert traces[key]==trace, f'Unmatched workload: {load} {host} {mode}'
    traces[key]=trace
    source[host]={'manifest':m,'flow_result_sha256':hashlib.sha256((d/'flow_result.csv').read_bytes()).hexdigest(),'trace_sha256':hashlib.sha256(trace).hexdigest()}
   assert manifests[0]['start_ns']==manifests[1]['start_ns']
   metrics.append(dict(load_percent=load,mode=mode,srpt_count=len(fs),mean_fct_us=float(np.mean(fs)),p99_fct_us=float(np.quantile(fs,.99)),deadline_count=nd,deadline_missed=nd-met,deadline_missed_percent=100*(nd-met)/nd))
   sources[f'{load}_{mode}']={'path':str(run.resolve()),'hosts':source}
 if not metrics:raise SystemExit('No collected Fig 17 runs under %s (missing: %s). Run sweep_dl.sh on both senders, then ./collect_and_plot.sh srpt_dl.' % (a.results, ', '.join(missing)))
 df=pd.DataFrame(metrics);df.to_csv(out/'srpt_dl_metrics.csv',index=False)
 plt.rcParams.update({'font.family':'DejaVu Sans','font.size':9,'axes.labelsize':9,'legend.fontsize':7.5,'xtick.labelsize':8.5,'ytick.labelsize':8.5,'pdf.fonttype':42,'axes.spines.top':False,'axes.spines.right':False,'axes.linewidth':.6,'lines.linewidth':1.25})
 fig,axes=plt.subplots(1,2,figsize=(5.4,2.15));fig.subplots_adjust(left=.105,right=.985,bottom=.30,top=.85,wspace=.29)
 colors={'dmart':'#B45309','reno':'#777777','cubic':'#CC79A7','dctcp':'#4477AA'};names={'dmart':'DMart','reno':'Reno','cubic':'CUBIC','dctcp':'DCTCP'}
 for mode in ['reno','cubic','dctcp','dmart']:
  d=df[df['mode']==mode].sort_values('load_percent')
  for field,style,marker in [('mean_fct_us','-','o'),('p99_fct_us','--','^')]:axes[0].plot(d.load_percent,d[field],color=colors[mode],ls=style,marker=marker,ms=3)
  axes[1].plot(d.load_percent,d.deadline_missed_percent,color=colors[mode],marker='o',ms=3,label=names[mode])
 for ax in axes:
  ax.set(xlim=(27,73),xticks=[30,50,70],xlabel='Offered load (%)');ax.grid(axis='y',color='#dddddd',lw=.45);ax.set_axisbelow(True)
 axes[0].set_yscale('log');axes[0].set_ylabel('SRPT FCT (µs)')
 axes[0].set_ylim(df.mean_fct_us.min()*.7,df.p99_fct_us.max()*20);axes[0].set_yticks([1e4,1e5,1e6,1e7])
 handles=[Line2D([0],[0],color=colors[m],label=names[m]) for m in ['reno','cubic','dctcp','dmart']]
 fig.legend(handles=handles,ncol=4,loc='lower center',bbox_to_anchor=(.545,.85),borderaxespad=0,borderpad=0,frameon=False,handlelength=1.8,columnspacing=1.6,handletextpad=.5,fontsize=9)
 axes[0].legend(handles=[Line2D([0],[0],color='#444444',ls=s,marker=m,ms=3,label=l) for s,m,l in [('-','o','Mean'),('--','^','99th %tile')]],ncol=2,loc='upper left',bbox_to_anchor=(0,.96),frameon=False,borderaxespad=.3)
 axes[1].set_yticks([0,10,20,30]);axes[1].set_ylabel('Deadline misses\n(%)');axes[1].set_ylim(0,min(100,max(10,df.deadline_missed_percent.max()*1.3)))
 for ax,label in zip(axes,['(a) Mean and 99th %tile FCT','(b) Deadline misses']):
  pos=ax.get_position();fig.text((pos.x0+pos.x1)/2,.035,label,ha='center',fontsize=9)
 if not a.save_only:plt.show(block=False);plt.pause(.2)
 fig.savefig(out/'srpt_dl_comparison.pdf');fig.savefig(out/'srpt_dl_comparison.png',dpi=240)
 meta={'runs':sources,'missing':missing,'fct':'Mean and linearly interpolated p99 over 1000 SRPT flows pooled across both senders; measured fct_us includes connection setup, matching srpt_only figure. Deadline flows excluded.','deadlines':'100 * misses / 1000 deadline flows; connections-ready + serialization + extra slack (1–10 ms); recomputed from raw results with existing accounting.','limitations':['One seed per load, no confidence intervals.','DMart uses different learned tables at different loads.','Reno 30% generator predates data-debug instrumentation; versions recorded per run.']}
 (out/'srpt_dl_comparison.json').write_text(json.dumps(meta,indent=2))
 print(df.to_string(index=False));print('Missing:',missing);print('Saved:',out/'srpt_dl_comparison.pdf')
 if not a.save_only:plt.show()
if __name__=='__main__':main()
