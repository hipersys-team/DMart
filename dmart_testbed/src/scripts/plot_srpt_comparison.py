#!/usr/bin/env python3
"""Reproduce the single-column sprt_only testbed figure from preserved runs."""
import argparse,json,csv
from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib
p=argparse.ArgumentParser();p.add_argument('--show',action='store_true');p.add_argument('--rtt-us',type=float,default=40);a=p.parse_args()
if not np.isfinite(a.rtt_us) or a.rtt_us<=0:raise ValueError('--rtt-us must be positive')
if not a.show:matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
HERE=Path(__file__).resolve().parent
from testbed_hosts import SENDERS
OUT=HERE/'output/pdf';OUT.mkdir(parents=True,exist_ok=True)
ROOT=HERE/'results/srpt_only'
metrics=[];paths={};manifests={}
for load in [30,50,70]:
 for mode in ['market','reno','cubic','dctcp']:
  prefixes=['dmart','market_golden_table'] if mode=='market' else [mode]
  found=[d for pre in prefixes for d in ROOT.glob(f'{pre}_dumbbell_2_servers_2000_flows_websearch_scale10_load{load}_seed1*') if d.is_dir()]
  if len(found)!=1:raise SystemExit(f'Expected exactly one collected run for {mode} at {load}% load under {ROOT}, found {len(found)}. Run sweep.sh on both senders, then ./collect_and_plot.sh srpt.')
  directory=found[0];paths[load,mode]=directory;dfs=[]
  for host in SENDERS:
   m=json.loads((directory/host/'experiment_manifest.json').read_text());manifests[load,mode,host]=m
   df=pd.read_csv(directory/host/'flow_result.csv')
   assert len(df)==1000 and (df.error==0).all() and (df.fct_us>0).all()
   assert m['threads']==8 and m['load']==load/100 and m['scale']==10
   assert json.loads((directory/host/'exit_status.json').read_text())['exit_code']==0
   dfs.append(df)
  df=pd.concat(dfs,ignore_index=True)
  # Compute each ratio before averaging; bytes * 8 / (Gbps * 1000) = us.
  normalized=df.fct_us/np.maximum(a.rtt_us,df.size_bytes*8/(m['link_gbps']*1000))
  metrics.append(dict(load_percent=load,mode=mode,count=len(df),mean_fct_us=float(df.fct_us.mean()),p99_fct_us=float(df.fct_us.quantile(.99)),mean_normalized_fct=float(normalized.mean())))
 for host in SENDERS:
  for baseline in ['reno','cubic','dctcp']:
   assert (paths[load,'market']/host/'trace.csv').read_bytes()==(paths[load,baseline]/host/'trace.csv').read_bytes()
   x,y=(manifests[load,mode,host] for mode in ['market',baseline])
   assert all(x.get(k)==y.get(k) for k in ['threads','cdf_sha256','seed','scale','load','flows_per_sender','link_gbps'])
 for mode in ['market','reno','cubic','dctcp']:
  assert manifests[load,mode,SENDERS[0]]['start_ns']==manifests[load,mode,SENDERS[1]]['start_ns']
pd.DataFrame(metrics).to_csv(OUT/'srpt_only_metrics.csv',index=False)
# Bandwidth window of panel (b) at 50% load; the FCT points come from the sweep runs.
load_for_window=50
bandwidth_paths={mode:paths[load_for_window,mode] for mode in ['reno','market']}
# The paper's window came from a separate DMart run; use it when present, else the sweep's own DMart run.
original_market=[d for d in ROOT.glob('market_dumbbell_2_servers_2000_flows_websearch_scale10_load50_seed1*') if d.is_dir()]
if len(original_market)==1:bandwidth_paths['market']=original_market[0]
ids=[220,32969,221,222]
trace=[]
for host in SENDERS:
 d=pd.read_csv(paths[load_for_window,'market']/host/'trace.csv',comment='#',header=None,names=['us','ip','port','size','fid']);trace.extend(d.to_dict('records'))
if not all(any(r['fid']==fid for r in trace) for fid in ids):
 # Highlighted flows of the paper's trace are absent: take the four largest flows that start inside the window.
 ids=[r['fid'] for r in sorted((r for r in trace if 2290000<=r['us']<=2350000),key=lambda r:-r['size'])[:4]]
selected=[next(r for r in trace if r['fid']==fid) for fid in ids]
start=2290000;end=2350000;bin_us=500
edges=np.arange(start,end+bin_us,bin_us)
series={}
for mode in ['reno','market']:
 bins=np.zeros((len(ids)+1,len(edges)-1))
 for host in SENDERS:
  directory=bandwidth_paths[mode]/host;m=json.loads((directory/'experiment_manifest.json').read_text())
  f=pd.read_csv(directory/'flow_result.csv');offsets=dict(zip(f.fid,(f.start_ns-m['start_ns'])/1000))
  d=pd.read_csv(directory/'bw_market.csv');d['end']=d.ts_us+d.flowid.map(offsets);d['begin']=d['end']-d.interval_us.clip(lower=1)
  d=d[(d['end']>start)&(d['begin']<end)&(d.bytes>0)]
  for r in d.itertuples(index=False):
   ix=ids.index(r.flowid)+1 if r.flowid in ids else 0
   lo=max(start,r.begin);hi=min(end,r.end)
   for k in range(max(0,int((lo-start)//bin_us)),min(len(edges)-1,int(np.ceil((hi-start)/bin_us)))):
    overlap=max(0,min(hi,edges[k+1])-max(lo,edges[k]))
    bins[ix,k]+=r.bytes*overlap/max(r.interval_us,1)*8/(bin_us*1000)
 series[mode]=bins
plt.rcParams.update({'font.family':'DejaVu Sans','font.size':9,'axes.labelsize':9,'axes.titlesize':8,'legend.fontsize':7.5,'xtick.labelsize':8.5,'ytick.labelsize':8.5,'pdf.fonttype':42,'ps.fonttype':42,'axes.spines.top':False,'axes.spines.right':False,'axes.linewidth':.6,'lines.linewidth':1.25})
# Horizontal arrangement: two FCT panels beside the paired bandwidth panel.
fig=plt.figure(figsize=(5.4,2.05))
ax1=fig.add_axes([.10,.32,.37,.61])
ax3=fig.add_axes([.58,.67,.385,.24]);ax4=fig.add_axes([.58,.32,.385,.24],sharex=ax3,sharey=ax3)
colors={'market':'#B45309','reno':'#777777','cubic':'#CC79A7','dctcp':'#4477AA'};names={'market':'DMart','reno':'Reno','cubic':'CUBIC','dctcp':'DCTCP'}
for mode in ['reno','cubic','dctcp','market']:
 rs=[r for r in metrics if r['mode']==mode];x=[r['load_percent'] for r in rs]
 for field,style,marker,stat in [('mean_fct_us','-','o','mean'),('p99_fct_us','--','^','p99')]:
  ax1.plot(x,[r[field] for r in rs],color=colors[mode],ls=style,marker=marker,ms=3,label=f'{names[mode]} {stat}')
for ax in [ax1]:
 ax.set_xticks([30,50,70]);ax.set_xlim(27,73);ax.set_xlabel('Offered load (%)');ax.set_yscale('log');ax.grid(axis='y',which='major',color='#dddddd',lw=.45);ax.set_axisbelow(True)
ax1.set_ylabel('FCT (µs)');ax1.set_ylim(2500,2e7)
transport_legend=ax1.legend(handles=[Line2D([0],[0],color=colors[m],lw=1.5,label=names[m]) for m in ['reno','cubic','dctcp','market']],ncol=4,frameon=False,loc='upper left',bbox_to_anchor=(0,1.08),columnspacing=.6,handlelength=1.1,handletextpad=.35,borderaxespad=.25,fontsize=7.5)
ax1.add_artist(transport_legend)
ax1.legend(handles=[Line2D([0],[0],color='#444444',ls=ls,marker=mk,ms=3,label=label) for ls,mk,label in [('-','o','Mean'),('--','^','99th %tile')]],ncol=2,frameon=False,loc='upper left',bbox_to_anchor=(0,.93),columnspacing=1,handlelength=1.5,borderaxespad=.25,fontsize=7.5)
flowcolors=['#c9cdd2','#4E79A7','#E39D32','#9C5FA0','#4C9A70'];labels=['Other']+[f'F{i+1}' for i,r in enumerate(selected)]
maxrate=max(v.sum(axis=0).max() for v in series.values());limit=max(60,np.ceil(maxrate/10)*10)
for ax,mode in [(ax3,'reno'),(ax4,'market')]:
 values=series[mode];ax.stackplot(edges/1000,np.column_stack([values,values[:,-1]]),colors=flowcolors,step='post',linewidth=0,alpha=.95)
 ax.set_ylim(0,limit);ax.set_xlim(start/1000,end/1000);ax.set_yticks([0,50] if limit<100 else [0,50,100]);ax.set_ylabel('');ax.axhline(50,color='#555555',lw=.6,ls='--');ax.text(.97,.81,names[mode],transform=ax.transAxes,ha='right',fontsize=8.5,fontweight='bold',bbox=dict(facecolor='white',edgecolor='none',alpha=.85,pad=1))
fig.text(.51,.615,'Stacked bandwidth\n(Gbps)',rotation=90,va='center',ha='center',fontsize=8.5)
fig.text(.285,.025,'(a) Mean and 99th %tile FCT',fontsize=9,ha='center')
fig.text(.78,.025,'(b) Stacked bandwidth, 50% load',fontsize=9,ha='center')
ax3.legend(handles=[Line2D([0],[0],color=c,lw=4,label=l) for c,l in zip(flowcolors,labels)],ncol=5,frameon=False,loc='lower left',bbox_to_anchor=(-.02,1.06),borderaxespad=0,columnspacing=.45,handlelength=.7,fontsize=7.5)
ax3.tick_params(labelbottom=False);ax4.set_xlabel('Time from scheduled start (ms)',labelpad=3);ax4.set_xticks([2290,2310,2330,2350])
if a.show:plt.show(block=False);plt.pause(.2)
fig.savefig(OUT/'srpt_only_comparison.pdf');fig.savefig(OUT/'srpt_only_comparison.png',dpi=220)
metadata={'normalization':f'Per-flow FCT_us / max({a.rtt_us},size_bytes*8/(50*1000)); arithmetic mean of 2000 ratios. RTT in us.','percentile':'pandas linear-interpolated 0.99 quantile over 2000 flows','runs':{f'{load}_{mode}':str(path) for (load,mode),path in paths.items()},'plotted_modes':['reno','cubic','market'],'excluded_from_plot':['dctcp'],'market_fct_source':'market_golden_table; learned SRPT table', 'bandwidth_runs':{mode:str(path) for mode,path in bandwidth_paths.items()},'bandwidth_load_percent':load_for_window,'bandwidth_window_us':[start,end],'bin_us':bin_us,'selected_flows':selected,'window_rule':'Original selected illustrative 50% window 2290–2350 ms with four overlapping Reno flows. Not a representative or randomly sampled window.','bandwidth':'ACK-derived bytes, split proportionally over measured intervals into 500us bins; stacked per-flow areas; band thickness is flow rate, top edge is aggregate rate; gray includes other flows. Same FIDs/colors and same scheduled-relative window in both modes. Not wire timestamps; peaks can exceed line rate due to ACK timing.','limitations':['One seed per load; no confidence intervals.','Market probe diagnostics enabled, adding measurement overhead.','Reno p99 near one second warrants separate investigation.','90% load omitted by request; raw runs retained.']}
(OUT/'srpt_only_comparison.json').write_text(json.dumps(metadata,indent=2))
(OUT/'README.md').write_text("""# sprt_only comparison figure

Rebuild from experiment/: `python3 plot_srpt_comparison.py --show` (live window plus saved PDF/PNG). All twelve analyzed runs have 2,000 successful flows and eight data connections per flow. Paired traces match byte-for-byte. DCTCP is retained in the metrics and provenance but omitted from this figure by request.

DMart FCT points come from the DMart sweep runs at all three loads. The bandwidth window are retained separately; see bandwidth_runs in the JSON.

Horizontal arrangement: (a) Reno, CUBIC, and DMart mean and p99 FCT in microseconds at 30%, 50%, and 70% load (logarithmic y-axis); (b) matched Reno/DMart ACK-derived bandwidth at 50% load, 2290–2350 ms. Stacked colored bands identify the same four flows; gray includes all others. Band thickness is each flow's rate, while the top edge is aggregate bandwidth. The window is illustrative, not randomly sampled. ACK-based peaks can exceed wire rate.

Normalized-FCT panel and 90% load points removed by request. Saved raw runs remain intact.

One seed per load; market diagnostics add overhead. See the JSON and CSV sidecars for provenance and values.
""")
print(pd.DataFrame(metrics).to_string(index=False));print('PDF:',OUT/'srpt_only_comparison.pdf','window',start,end,'peak',maxrate)
if a.show:plt.show()
