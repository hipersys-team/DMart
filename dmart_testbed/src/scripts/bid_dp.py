#!/usr/bin/env python3
"""Testbed policy solver adapted from scripts/bid_dp.py.
SRPT: same size-shaped waiting penalty; exact discrete renewal optimization
min_b (penalty + E[price * 1(price<b)]) / P(price<b).
Deadline: original ns-3 solver slack-state recursion; service and slack quantized to 72 us.
These are model-based DP policies, not online reinforcement learning.
"""
import argparse,hashlib,json
from pathlib import Path
import numpy as np

# Probability that winning one service slot preserves extra slack.
DL_P = 0.95

def environment(path):
    a=np.loadtxt(path,delimiter=',',ndmin=2)
    if a.shape[1]!=2 or not np.isfinite(a).all() or not np.array_equal(a[:,0],np.arange(len(a))) or np.any(np.diff(a[:,1])<0) or np.any((a[:,1]<0)|(a[:,1]>1)) or not np.isclose(a[-1,1],1):raise ValueError('Need normalized inclusive CDF on consecutive integer prices')
    mass=np.diff(np.r_[0,a[:,1]]);F=np.r_[0,a[:-1,1]];cost=np.r_[0,np.cumsum(mass*a[:,0])[:-1]]
    return a[:,0],F,cost

def srpt(prices,F,cost,states,w,epsilon):
    n=np.arange(states);penalty=300*w*(1-epsilon*n/max(1,states-1));policy=np.zeros(states,dtype=int)
    valid=(prices>=1)&(F>0)
    if not valid.any():raise ValueError('No action can win under strict ties and this cap')
    for i,c in enumerate(penalty):
        objective=np.full(len(prices),np.inf);objective[valid]=(c+cost[valid])/F[valid]
        policy[i]=int(prices[np.argmin(objective)])
    if np.any(np.diff(policy)>0):raise AssertionError('Nonmonotone SRPT policy')
    return policy

def deadline(prices,F,cost,max_size,slots,reward,win_preserves_slack=DL_P):
    # Original scripts/bid_dp.py deadline recursion: column is EXTRA slack.
    # A win reduces work, preserving slack with probability .95; a loss spends slack.
    V=np.zeros((max_size+1,slots+1));B=np.ones_like(V,dtype=int)
    for slack in range(1,slots+1):V[0,slack]=reward+min(.15*reward,slack*.15*reward/15)
    cap=float(prices[np.argmax(F>=F[-1])])
    for n in range(1,max_size+1):
        for slack in range(1,slots+1):
            win=win_preserves_slack*V[n-1,slack]+(1-win_preserves_slack)*V[n-1,slack-1]
            lose=V[n,slack-1]
            q=F*(1+win)+(1-F)*lose-cost
            V[n,slack]=q.max()
            B[n,slack]=int(np.rint(max(1,min(max(1+win-lose,0),cap))))
    return B

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cdf',type=Path,required=True,help='price_cdf.csv produced by plot_bid.py');p.add_argument('--out',type=Path,required=True)
    p.add_argument('--srpt-w',type=float,default=1.2);p.add_argument('--epsilon',type=float,default=.9);p.add_argument('--quantum-bytes',type=int,default=65536);p.add_argument('--states',type=int,default=6000)
    p.add_argument('--dl-p',type=float,default=DL_P,help='Probability a win preserves extra slack (0..1)');p.add_argument('--deadline-w',type=float,default=.5);p.add_argument('--slot-us',type=float,default=72.0);p.add_argument('--link-gbps',type=float,default=50);p.add_argument('--max-slack-us',type=float,default=10080);p.add_argument('--max-flow-bytes',type=int,default=300000000);p.add_argument('--show',action='store_true');a=p.parse_args()
    if not all(np.isfinite(x) and x>0 for x in [a.srpt_w,a.deadline_w,a.slot_us,a.link_gbps,a.max_slack_us,a.quantum_bytes,a.states,a.max_flow_bytes]) or not 0<=a.epsilon<1:p.error('Invalid solver parameters')
    if not np.isfinite(a.dl_p) or not 0<=a.dl_p<=1:p.error('--dl-p must be between 0 and 1')
    if a.slot_us!=72 or a.link_gbps!=50:p.error('The testbed runtime requires --slot-us 72 and --link-gbps 50')
    a.out.mkdir(parents=True,exist_ok=True)
    prices,F,cost=environment(a.cdf)
    policy=srpt(prices,F,cost,a.states,a.srpt_w,a.epsilon)
    np.savetxt(a.out/'srpt_bid_strategy_0.csv',np.c_[np.arange(a.states),policy],delimiter=',',fmt='%d')
    service=a.slot_us*a.link_gbps*1000/8;n=int(np.ceil(a.max_flow_bytes/service));t=int(np.floor(a.max_slack_us/a.slot_us))
    B=deadline(prices,F,cost,n,t,120000*a.deadline_w,win_preserves_slack=a.dl_p)
    X,Y=np.indices(B.shape);np.savetxt(a.out/'dl_bid_strategy_0.csv',np.c_[X.ravel(),Y.ravel(),B.ravel()],delimiter=',',fmt='%d')
    meta=dict(cdf=str(a.cdf.resolve()),cdf_sha256=hashlib.sha256(a.cdf.read_bytes()).hexdigest(),srpt=dict(w=a.srpt_w,base_penalty=300,epsilon=a.epsilon,states=a.states,quantum_bytes=a.quantum_bytes,state='floor(remaining_unacked_bytes/quantum_bytes); clamp last state',bid_min=int(policy.min()),bid_max=int(policy.max()),distinct_bids=int(len(np.unique(policy))),method='exact discrete renewal Bellman solution; size-shaped penalty adapted from scripts/bid_dp.py'),deadline=dict(w=a.deadline_w,reward=120000*a.deadline_w,slot_us=a.slot_us,service_bytes_per_win=service,state='ns3: fs=max(1,floor(service_us/72)); dl=max(1,floor(time_left_us/72)); slack=dl-fs; bid 1 if fs>=dl',max_size_slots=n,max_slack_slots=t,csv_columns=['remaining_fct_slots','extra_slack_slots','bid'],plot_units='auction slots on both deadline axes; 1 slot = 72 us',plot_fct_slots=[0,100],plot_slack_slots=[0,t],method=f'original slack-state Bellman recursion; win preserves slack with P={a.dl_p:g}, loses one otherwise; loss consumes one slack unit',win_preserves_slack=a.dl_p,deployment='flow_gen --deadline-table; optional sixth trace column is extra slack in us'),assumptions=['IID stationary observed price distribution, unchanged by our new bids.','Strict price<bid; ties treated as losses.',f'Deadline uses DL_P={a.dl_p:g} (not fitted from these samples); 72us quantization and 50Gbps serialization.','SRPT penalty unit uses 65536-byte service states to match the existing loader; not a simulator RTT.','Objective values are explicit defaults from the original solver, not inferred from data or tuned to FCT.'])
    meta['solver_sha256']=hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    (a.out/'policy_manifest.json').write_text(json.dumps(meta,indent=2));print(json.dumps(meta,indent=2))
    import matplotlib
    if not a.show:matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig,ax=plt.subplots(1,2,figsize=(8,3),layout='constrained');ax[0].plot(np.arange(a.states)*a.quantum_bytes/1e6,policy);ax[0].set(xlabel='Remaining bytes (MB)',ylabel='SRPT bid')
    from matplotlib.ticker import MaxNLocator
    im=ax[1].imshow(B.T,origin='lower',aspect='auto',interpolation='nearest',extent=[-.5,n+.5,-.5,t+.5])
    ax[1].set(xlabel='Remaining FCT (auction slots)',ylabel='Extra slack (auction slots)',title='Deadline policy: 1 slot = 72 µs',xlim=(0,100),ylim=(0,t))
    ax[1].xaxis.set_major_locator(MaxNLocator(integer=True));ax[1].yaxis.set_major_locator(MaxNLocator(integer=True))
    fig.colorbar(im,ax=ax[1],label='Bid')
    if a.show:plt.show(block=False);plt.pause(.2)
    fig.savefig(a.out/'bid_policies.png',dpi=180)
    if a.show:plt.show()
if __name__=='__main__':main()
