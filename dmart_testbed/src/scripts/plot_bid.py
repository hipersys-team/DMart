#!/usr/bin/env python3
"""Fit an empirical switch-price CDF from raw bid_logger events.csv files.
Unlike the simulator plot_bid.py, no KDE, synthetic bootstrap or implicit EWMA.
Samples are probe ACK feedback, weighted equally per observation (not per flow).
"""
import argparse,hashlib,json
from testbed_hosts import SENDERS
from pathlib import Path
import numpy as np
import pandas as pd

def fit(paths,out,cap=6000):
    out.mkdir(parents=True,exist_ok=True);counts=np.zeros(cap+1,dtype=np.int64);sources=[]
    for path in paths:
        df=pd.read_csv(path); required={'ts_ns','cookie','probe','datareq','win'}
        if not required.issubset(df):raise ValueError(f'{path}: missing columns {required-set(df)}')
        raw=len(df);df=df[df.probe==1].copy();probe=len(df)
        if not df.win.isin([0,1]).all():raise ValueError('Invalid WIN flag')
        # Retain repeated equal prices: they are real observations. Only exact duplicate events removed.
        df=df.drop_duplicates();v=df.datareq.to_numpy(dtype=float)
        if not len(v) or not np.isfinite(v).all() or np.any(v!=np.floor(v)) or np.any((v<0)|(v>cap)):raise ValueError(f'{path}: empty/invalid price samples')
        counts+=np.bincount(v.astype(int),minlength=cap+1)
        sources.append(dict(path=str(path.resolve()),sha256=hashlib.sha256(path.read_bytes()).hexdigest(),rows=raw,probe_rows=probe,samples=len(v),duplicates_removed=probe-len(v),wins=int(df.win.sum()),losses=int((df.win==0).sum())))
    if not counts.sum():raise ValueError('No recorded probe prices')
    prices=np.arange(cap+1);cdf=np.cumsum(counts)/counts.sum()
    np.savetxt(out/'price_cdf.csv',np.c_[prices,cdf],delimiter=',',fmt=['%d','%.17g'])
    np.savetxt(out/'price_histogram.csv',np.c_[prices,counts],delimiter=',',fmt='%d',header='price,count',comments='')
    meta=dict(sources=sources,field='datareq',filter='probe==1; exact duplicate rows removed',weighting='one weight per recorded probe feedback; pooled senders',samples=int(counts.sum()),max_bid=cap,mean_price=float(prices@counts/counts.sum()),cap_mass=float(counts[-1]/counts.sum()),win_rule='strict price < bid; ties conservatively lose; actual switch tie behavior may differ',limitations=['Feedback samples depend on the existing SRPT policy and probe timing.','Recorded feedback may include own-bid contamination or multiple-link effects; empirical model does not correct these.','No guarantees under the changed population of policies.'])
    (out/'price_model.json').write_text(json.dumps(meta,indent=2));return meta

def plot(out,show,headless=True):
    import matplotlib
    if not show and headless:matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    h=np.loadtxt(out/'price_histogram.csv',delimiter=',',skiprows=1);c=np.loadtxt(out/'price_cdf.csv',delimiter=',')
    fig,ax=plt.subplots(1,2,figsize=(7,2.8),layout='constrained')
    ax[0].plot(h[:,0],h[:,1]/h[:,1].sum());ax[0].set(xlabel='Observed switch price',ylabel='Probability mass')
    ax[1].plot(c[:,0],c[:,1]);ax[1].set(xlabel='Observed switch price',ylabel='Empirical CDF',ylim=(0,1.02))
    if show:plt.show(block=False);plt.pause(.2)
    fig.savefig(out/'observed_prices.png',dpi=180)
    if show:plt.show()
    else:plt.close(fig)

def latest_events(run=None):
    run=Path(run) if run else Path(__file__).resolve().parent/"results/latest"
    metas=[json.loads((run/h/"experiment_manifest.json").read_text()) for h in SENDERS]
    for k in ["start_ns","load","mode"]:
        if metas[0].get(k)!=metas[1].get(k):raise ValueError(f"Mismatched sender manifests: {k}")
    if metas[0]["mode"]!="dmart":raise ValueError("Latest collected run is not DMart; select a market run with --run")
    for h in SENDERS:
        if json.loads((run/h/"exit_status.json").read_text())["exit_code"]:raise ValueError("Run failed")
    print(f"Source run: {run.resolve()}, load={metas[0].get('load')}, start_ns={metas[0]['start_ns']}",flush=True)
    return [run/h/"events.csv" for h in SENDERS]

def main():
    p=argparse.ArgumentParser(description=__doc__);g=p.add_mutually_exclusive_group();g.add_argument('--events',type=Path,nargs='+');g.add_argument('--run',type=Path,help='Collected run; defaults to experiment/results/latest');p.add_argument('--out',type=Path,required=True);p.add_argument('--max-bid',type=int,default=6000);p.add_argument('--show',action='store_true');a=p.parse_args()
    if a.max_bid<1: p.error('max-bid must be positive')
    print(json.dumps(fit(a.events or latest_events(a.run),a.out,a.max_bid),indent=2));plot(a.out,a.show)
if __name__=='__main__':main()
