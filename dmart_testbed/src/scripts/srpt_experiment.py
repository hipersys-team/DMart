#!/usr/bin/env python3
"""Generate saved two-sender workloads, run one sender, and summarize paired results."""
import argparse, bisect, csv, hashlib, json, math, random, shutil, subprocess, time, fcntl, tempfile, os, getpass
from decimal import Decimal
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / 'host'   # built binaries: flow_gen, bid_logger (make -C ../host)
# Where the senders are and where this directory lives on them (for 'collect').
from testbed_hosts import SENDERS as _SENDERS, RECEIVER_OF, STAR_HOSTS, LINK_GBPS, SSH_DOMAIN, SSH_HOST
SENDERS = os.environ.get('TESTBED_SENDERS', ' '.join(_SENDERS)).split()
SSH_USER = os.environ.get('TESTBED_USER', getpass.getuser())
def _remote_dir():
    here = Path(__file__).resolve()
    try: return str(here.parent.relative_to(Path.home()))
    except ValueError: return 'dmart_testbed/src/scripts'
REMOTE_DIR = os.environ.get('TESTBED_REMOTE_DIR', _remote_dir())
SSH_DOMAIN = os.environ.get('TESTBED_DOMAIN', SSH_DOMAIN)
if os.environ.get('TESTBED_SSH_HOSTS'):            # ssh addresses in SENDERS order
    SSH_HOST = dict(zip(SENDERS, os.environ['TESTBED_SSH_HOSTS'].split()))
def _ssh_host(h):
    addr = SSH_HOST.get(h) or (h if ('.' in h or not SSH_DOMAIN) else f'{h}.{SSH_DOMAIN}')
    return f'{SSH_USER}@{addr}'
def local_host():
    """Which sender this machine is: DMART_HOST, else the short host name."""
    import socket
    return os.environ.get('DMART_HOST') or socket.gethostname().split('.')[0]

def add_distribution_args(parser):
    parser.add_argument('--distribution', choices=['websearch', 'uniform', 'long'], default='websearch',
                        help='Size CDF: websearch; uniform 1–10 MB; long 10–100 MB (decimal MB, before --scale)')
    parser.add_argument('--cdf', type=Path, help='Custom size_bytes,cumulative_probability file; overrides --distribution')

def distribution_path(a):
    return getattr(a, 'cdf', None) or Path(__file__).resolve().parent / (getattr(a, 'distribution', 'websearch') + '_cdf.txt')

def cdf_read(path):
    rows = [tuple(map(float, s.replace(',', ' ').split())) for s in Path(path).read_text().splitlines() if s.strip() and not s.startswith('#')]
    if any(len(r)!=2 or not all(math.isfinite(v) for v in r) for r in rows) or len(rows)<2 or rows[0][1]!=0 or rows[-1][1]!=1 or any(a[0]>b[0] or a[1]>=b[1] for a,b in zip(rows,rows[1:])) or rows[0][0]<=0:
        raise ValueError('CDF must have increasing probabilities from 0 to 1 and nondecreasing positive byte sizes')
    return rows

def sample(rows, u):
    i=max(1,bisect.bisect_left([r[1] for r in rows],u))
    a,b=rows[i-1],rows[i]
    return a[0]+(b[0]-a[0])*(u-a[1])/(b[1]-a[1])

def mean_size(rows):
    # Same piecewise-linear inverse CDF as flow_gen; integral, not endpoint mean.
    return sum((b[1]-a[1])*(a[0]+b[0])/2 for a,b in zip(rows,rows[1:]))

def generate(a):
    cdf=distribution_path(a)
    rows=cdf_read(cdf)
    count=getattr(a,'flows_per_sender',None)
    if count is not None and not 1<=count<=32767: raise ValueError('--flows-per-sender must be between 1 and 32767 (unique flow IDs)')
    if count is None and (a.duration is None or a.duration<=0): raise ValueError('Specify a positive duration or flow count')
    if a.link_gbps<=0 or any(x<=0 for x in a.scales) or any(not 0<x<1 for x in a.loads): raise ValueError('Invalid duration, scale, load or link')
    a.out.mkdir(parents=True,exist_ok=True)
    for scale in a.scales:
      for load in a.loads:
       for seed in a.seeds:
        case=a.out/f'poisson_s{scale:g}_l{load:g}_seed{seed}'
        case.mkdir()  # Never silently overwrite an existing trace.
        mean=mean_size(rows)*scale
        rate=load*a.link_gbps*1e9/(2*8*mean)
        quantum=max(65536,math.ceil(rows[-1][0]*scale/5998))
        meta=dict(kind='poisson',scale=scale,load=load,seed=seed,duration_s=a.duration,flows_per_sender=count,link_gbps=a.link_gbps,
                  mean_bytes=mean,rate_per_sender=rate,srpt_quantum=quantum,
                  distribution='custom' if getattr(a,'cdf',None) else getattr(a,'distribution','websearch'),
                  cdf_rows=rows,cdf_sha256=hashlib.sha256(cdf.read_bytes()).hexdigest(),sampling='linear inverse CDF; integer bytes',hosts={})
        for j,(host,ip) in enumerate([(h,RECEIVER_OF[h]) for h in SENDERS]):
            # Separate arrival and size streams; scale changes preserve size quantiles.
            arrival=random.Random(seed*100+2*j); sizes=random.Random(seed*100+2*j+1)
            t=0; flows=[]
            while count is None or len(flows)<count:
                t+=arrival.expovariate(rate)
                if count is None and t>=a.duration: break
                if len(flows)>=32767: raise ValueError('Trace exceeds unique flow IDs; reduce duration')
                flows.append((round(t*1e6),ip,5201,max(1,int(sample(rows,sizes.random())*scale)),j*32767+len(flows)+1))
            if not flows: raise ValueError('Empty sender trace; increase duration')
            write_trace(case/(host+'.csv'),flows)
            meta['hosts'][host]=dict(count=len(flows),bytes=sum(r[3] for r in flows),last_arrival_us=flows[-1][0],sha256=hashlib.sha256((case/(host+'.csv')).read_bytes()).hexdigest())
        (case/'manifest.json').write_text(json.dumps(meta,indent=2))
    case=a.out/'preemption';case.mkdir()
    write_trace(case/(SENDERS[0]+'.csv'),[(0,RECEIVER_OF[SENDERS[0]],5201,100000000,1)])
    write_trace(case/(SENDERS[1]+'.csv'),[(1000,RECEIVER_OF[SENDERS[1]],5201,10000000,32768)])
    (case/'manifest.json').write_text(json.dumps(dict(kind='preemption',link_gbps=a.link_gbps,srpt_quantum=65536,large_bytes=100000000,small_bytes=10000000,small_offset_us=1000),indent=2))
    print('Generated cases in',a.out)

def write_trace(path,rows):
    with path.open('w') as f:
        f.write('# offset_us,dst_ip,port,size_bytes,fid'+(',extra_slack_us' if rows and len(rows[0])==6 else '')+'\n')
        csv.writer(f).writerows(rows)

def read_trace(path):
    with path.open() as f: return list(csv.reader(line for line in f if not line.startswith('#')))

def run(a):
    out=a.out.resolve()
    out.parent.mkdir(parents=True,exist_ok=True)
    with (out.parent/(out.name+'.lock')).open('a') as lock:
        try: fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        except BlockingIOError: raise SystemExit('This output is already used by an active run.')
        run_locked(a)

def run_locked(a):
    start=int(Decimal(a.start_at)*1000000000)
    if start<time.time_ns()+2000000000: raise ValueError('Allow at least 2 seconds before common start')
    case=a.case.resolve(); meta=json.loads((case/'manifest.json').read_text())
    table=getattr(a,'srpt_table',None)
    if table and a.mode!='dmart': raise ValueError('SRPT table requires DMart')
    table_bytes=Path(table).read_bytes() if table else None
    deadline_table=getattr(a,'deadline_table',None)
    if deadline_table and a.mode!='dmart': raise ValueError('Deadline table requires DMart')
    if deadline_table and meta['link_gbps']!=50: raise ValueError('Deadline runtime uses 50 Gbps and 72 us states')
    deadline_bytes=Path(deadline_table).read_bytes() if deadline_table else None
    trace_rows=read_trace(case/(a.host+'.csv'))
    if any(len(r)>5 and int(r[5])>0 for r in trace_rows) and a.mode=='dmart' and deadline_bytes is None:
        raise ValueError('Deadline trace requires --deadline-table with DMart')
    a.out=a.out.resolve()
    if a.out.exists():
        archive=a.out.parent/'archive'
        archive.mkdir(exist_ok=True)
        previous=archive/(a.out.name+'-'+str(time.time_ns()))
        a.out.rename(previous)
        print('Previous results archived:',previous,flush=True)
    a.out.mkdir(parents=True)
    shutil.copy(case/(a.host+'.csv'),a.out/'trace.csv')
    meta.update(generator_sha256=hashlib.sha256((ROOT/'flow_gen').read_bytes()).hexdigest(),
                generator_version=subprocess.check_output([str(ROOT/'flow_gen'),'--version'],text=True).strip(),
                host=a.host,mode=a.mode,threads=a.threads,start_ns=start,
                clock_offset_ns=time.time_ns()-time.monotonic_ns(),trace_sha256=hashlib.sha256((a.out/'trace.csv').read_bytes()).hexdigest())
    if 'connections-ready-v1' in meta['generator_version']:
        meta['deadline_clock_basis']='connections_ready'
    if table_bytes is not None:
        (a.out/'srpt_policy.csv').write_bytes(table_bytes)
        meta.update(srpt_table_sha256=hashlib.sha256(table_bytes).hexdigest(),srpt_table_state='floor(remaining_unacked_bytes/srpt_quantum); clamp to last row')
    if deadline_bytes is not None:
        (a.out/'deadline_policy.csv').write_bytes(deadline_bytes)
        meta.update(deadline_table_sha256=hashlib.sha256(deadline_bytes).hexdigest(),deadline_slot_us=72,deadline_link_gbps=50,deadline_anchor='connections ready + serialization time + sampled extra slack')
    if meta.get('objective_mix')=='srpt_dl' and 'data-debug-v1' in meta['generator_version']:
        meta['data_debug']=dict(interval_us=1000,ring_samples_per_connection=256,flush='after flow and probe completion')
    (a.out/'experiment_manifest.json').write_text(json.dumps(meta,indent=2))
    cmd=[str(ROOT/'flow_gen'),'--trace',str(a.out/'trace.csv'),'--trace-start-ns',str(start),'--dispatch-log',str(a.out/'dispatch.csv'),
         '--threads',str(a.threads),'--srpt-quantum',str(meta['srpt_quantum']),'--log',str(a.out/'flow_result.csv'),'--bwlog',str(a.out/'bw_market.csv'),'--bwint',str(a.bwint)]
    if table_bytes is not None: cmd += ['--srpt-table',str(a.out/'srpt_policy.csv')]
    if deadline_bytes is not None: cmd += ['--deadline-table',str(a.out/'deadline_policy.csv')]
    if meta.get('data_debug'):
        (a.out/'data_debug').mkdir()
        cmd += ['--data-log-dir',str(a.out/'data_debug')]
    if a.mode=='dmart':
        (a.out/'probe_debug').mkdir()
        cmd += ['--probe-log-dir',str(a.out/'probe_debug')]
    logger=None
    with (a.out/'sender.log').open('w') as log, (a.out/'logger.log').open('w') as ll:
      try:
        if a.mode!='dmart': cmd += ['--cc',a.mode]
        else:
            if subprocess.run(['pgrep','-x','bid_logger'],stdout=subprocess.DEVNULL).returncode==0: raise ValueError('Existing bid_logger: stop it before this run')
            logger=subprocess.Popen([str(ROOT/'bid_logger'),'--out',str(a.out/'events.csv'),'--overwrite'],stdout=ll,stderr=subprocess.STDOUT)
            time.sleep(.1)
            if logger.poll() is not None: raise RuntimeError('bid_logger failed; see logger.log')
        # Keep a complete log while exposing flow completions and the C
        # generator's summary in the terminal. Line buffering avoids waiting
        # for a pipe-sized stdio buffer before displaying completed flows.
        launch = ['stdbuf','-oL','-eL',*cmd] if shutil.which('stdbuf') else cmd
        with subprocess.Popen(launch,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,bufsize=1) as process:
            for line in process.stdout:
                log.write(line);log.flush()
                print(line,end='',flush=True)
            rc=process.wait()
        (a.out/'exit_status.json').write_text(json.dumps({'exit_code':rc}))
        if meta.get('objective_mix')=='srpt_dl' and (a.out/'flow_result.csv').exists():
            from srpt_dl_workload import save_summary
            save_summary(a.out)
        if rc: raise RuntimeError('Replay failed; see sender.log')
      finally:
        if logger:
            logger.terminate()
            try: logger.wait(timeout=3)
            except subprocess.TimeoutExpired: logger.kill();logger.wait()
    print(f'Finished {a.mode}: host={a.host}, threads={a.threads}, results={a.out} (bid_loader left running)')

def dict_rows(path):
    with path.open() as f: return list(csv.DictReader(f))

def quantile(v,p):
    v=sorted(v); x=(len(v)-1)*p; i=int(x)
    return v[i]+(v[min(i+1,len(v)-1)]-v[i])*(x-i) if v else None

def ideal_fct_us(size_bytes, link_gbps, rtt_us=40):
    if not math.isfinite(rtt_us) or rtt_us<=0: raise ValueError('RTT must be positive and finite')
    return max(rtt_us,size_bytes*8/(link_gbps*1000))

def analyze(a):
    observations=[];lateness=[];completion=[];errors=[];meta0=None;seen=set()
    for directory in a.runs:
        meta=json.loads((directory/'experiment_manifest.json').read_text())
        if meta['host'] in seen: raise ValueError('Duplicate sender')
        seen.add(meta['host'])
        if meta0 and any(meta.get(k)!=meta0.get(k) for k in ['kind','seed','scale','load','start_ns','mode','threads','link_gbps','cdf_sha256','objective_mix','deadline_fraction','slack_min_us','slack_max_us','mix_seed','srpt_bytes','deadline_bytes','offset_us','slack_us']): raise ValueError('Runs are not the same experiment/mode')
        meta0=meta
        expected=read_trace(directory/'trace.csv')
        dispatch={int(r['id']):r for r in dict_rows(directory/'dispatch.csv')}
        results=dict_rows(directory/'flow_result.csv')
        if len(results)!=len(expected): errors.append(f'{meta["host"]}: missing flow results')
        status=directory/'exit_status.json'
        if not status.exists() or json.loads(status.read_text())['exit_code']:errors.append(f'{meta["host"]}: unsuccessful or unconfirmed replay')
        for r in results:
            i=int(r['id']);size=int(r['size_bytes']);fct=int(r['fct_us'])
            if i not in dispatch or i>=len(expected) or size!=int(expected[i][3]) or int(r['fid'])!=int(expected[i][4]): raise ValueError('Trace/result mismatch')
            if fct<=0 or int(r.get('error',0)): errors.append(f'{meta["host"]}: failed flow {i}');continue
            ideal=ideal_fct_us(size,meta['link_gbps'],getattr(a,'rtt_us',40))
            late=float(dispatch[i]['lateness_us']);lateness.append(late)
            end=int(r['end_ns']);completion.append(end)
            observations.append(dict(host=meta['host'],id=i,fid=int(r['fid']),size_bytes=size,fct_us=fct,ideal_fct_us=ideal,normalized_fct=fct/ideal,
                                     dispatch_lateness_us=late,completion_ns=end))
    if seen!=set(SENDERS): raise ValueError('Supply results from both senders')
    buckets={}
    for lo,hi in [(0,100000),(100000,1000000),(1000000,10000000),(10000000,float('inf'))]:
        v=[r for r in observations if lo<r['size_bytes']<=hi]
        if v:buckets[f'{lo}<bytes<={hi}']=metrics(v)
    if not observations: raise ValueError('No successful flows')
    duration=(max(completion)-meta0['start_ns'])/1e9
    report=dict(overall=metrics(observations),size_buckets=buckets,dispatch_lateness_us=dict(p50=quantile(lateness,.5),p99=quantile(lateness,.99),max=max(lateness)),
                aggregate_goodput_gbps=sum(r['size_bytes'] for r in observations)*8/duration/1e9,
                goodput_window='scheduled origin through estimated last completion, including drain',errors=errors,
                normalization=dict(formula='FCT / max(RTT, 8*size/link_rate)',rtt_us=getattr(a,'rtt_us',40)),
                caveats=['FCT includes flow setup; the ideal uses max(RTT, serialization time), not an isolated-flow measurement.',
                         'Dispatch timestamps are scheduler launches, not wire starts. Cross-host timing requires synchronized clocks.',
                         'Large dispatch lateness invalidates an intended open-loop load comparison.'])
    if meta0['kind']=='preemption':
        ends={r['host']:r['completion_ns'] for r in observations}
        report['small_finished_before_large']=ends[SENDERS[1]]<ends[SENDERS[0]]
        report['preemption_note']='Completion ordering alone does not prove auction preemption; inspect events.csv bid/WIN transitions.'
    a.out.mkdir(parents=True,exist_ok=True)
    if meta0.get('objective_mix')=='srpt_dl':
        from srpt_dl_workload import combined
        report['all_flow_diagnostics']=report.pop('overall')
        report['objective_metrics']=combined(a.runs)
        print('SRPT/deadline metrics:',json.dumps(report['objective_metrics']),flush=True)
    (a.out/'summary.json').write_text(json.dumps(report,indent=2))
    with (a.out/'flows.csv').open('w') as f:
        w=csv.DictWriter(f,fieldnames=list(observations[0]));w.writeheader();w.writerows(observations)
    print(f"Mode: {meta0['mode']} | successful flows: {len(observations)}",flush=True)
    for name,value in report.get('overall',{}).items():
        print(f'  {name}: {value:.3f}' if isinstance(value,float) else f'  {name}: {value}',flush=True)
    print(f"  aggregate_goodput_gbps: {report['aggregate_goodput_gbps']:.3f}",flush=True)
    print(f"  dispatch_lateness_p99_us: {report['dispatch_lateness_us']['p99']:.3f}",flush=True)
    if errors: print('INVALID/INCOMPLETE RUN:',errors,flush=True)
    if a.plot: plot_results(a.runs,a.out,show=not getattr(a,'save_only',False))
    print('Saved summary.json and flows.csv to',a.out)
    if errors: print('INVALID/INCOMPLETE RUN:',errors)

def collect(a):
    out=a.out.resolve()
    out.parent.mkdir(parents=True,exist_ok=True)
    remote_paths = {}
    if getattr(a, 'latest', False):
        query = '''import pathlib,json
root=pathlib.Path.home()/'REMOTE_DIR_PLACEHOLDER'
runs=root/'runs'
candidates=[]
for status in runs.glob('*/exit_status.json'):
 try:
  if json.loads(status.read_text())['exit_code']==0 and (status.parent/'experiment_manifest.json').exists():
   candidates.append(status)
 except (ValueError,KeyError,OSError): pass
if not candidates: raise SystemExit('No completed runs found')
latest=max(candidates,key=lambda p:p.stat().st_mtime_ns)
print(latest.parent.relative_to(root))
'''
        query=query.replace('REMOTE_DIR_PLACEHOLDER',REMOTE_DIR)
        for host in SENDERS:
            result=subprocess.run(['ssh','-oBatchMode=yes',_ssh_host(host),'python3 -'],input=query,text=True,capture_output=True,check=True)
            remote_paths[host]=result.stdout.strip()
    else:
        remote_paths={host:a.remote_run for host in SENDERS}
    for path in remote_paths.values():
        if not path or any(c not in 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/.' for c in path) or '..' in Path(path).parts:
            raise ValueError('Invalid remote run path')
    with (out.parent/(out.name+'.collect.lock')).open('a') as lock:
        try: fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        except BlockingIOError: raise SystemExit('Collection already in progress for this destination.')
        staging=Path(tempfile.mkdtemp(prefix='.'+out.name+'-',dir=out.parent))
        previous=None
        try:
            # rsync with compression; the per-packet debug dumps (probe_debug/, events.csv, ~190 MB
            # per DMart run) are only needed for bid-table fitting: TESTBED_COLLECT_FULL=1 keeps them.
            excludes=[] if os.environ.get('TESTBED_COLLECT_FULL') else ['--exclude','probe_debug','--exclude','events.csv']
            for host in SENDERS:
                subprocess.run(['rsync','-az',*excludes,f'{_ssh_host(host)}:{REMOTE_DIR}/{remote_paths[host]}/',str(staging/host)+'/'],check=True)
            manifests=[json.loads((staging/h/'experiment_manifest.json').read_text()) for h in SENDERS]
            keys=['kind','seed','scale','load','flows_per_sender','duration_s','start_ns','mode','threads','link_gbps','srpt_quantum','cdf_sha256','objective_mix','deadline_fraction','slack_min_us','slack_max_us','mix_seed','srpt_bytes','deadline_bytes','offset_us','slack_us']
            if any(manifests[0].get(k)!=manifests[1].get(k) for k in keys):
                raise ValueError('Newest sender runs do not match. Complete the same experiment on both senders before collecting.')
            print('Selected:',remote_paths)
            if out.exists():
                archive=out.parent/'archive';archive.mkdir(exist_ok=True)
                previous=archive/(out.name+'-'+str(time.time_ns()))
                out.rename(previous)
            try: staging.rename(out)
            except BaseException:
                if previous is not None: previous.rename(out)
                raise
            if previous is not None: print('Previous collection archived:',previous)
        finally:
            if staging.exists(): shutil.rmtree(staging)
    print('Collected both senders into',out)


def plot_results(runs, out, show=True):
    import matplotlib
    if not show: matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    import pandas as pd
    from plot_bw import aggregate_flow
    sanity=json.loads((runs[0]/'experiment_manifest.json').read_text()).get('kind')=='srpt_dl_sanity'
    fig,axes=plt.subplots(4 if sanity else 3,1,figsize=(9,9 if sanity else 7),sharex=True)
    plotted_flows=0
    for directory in runs:
        meta=json.loads((directory/'experiment_manifest.json').read_text())
        results=dict_rows(directory/'flow_result.csv')
        origins={int(r['fid']):(int(r['start_ns'])-meta['start_ns'])/1000 for r in results if not int(r.get('error',0))}
        df=pd.read_csv(directory/'bw_market.csv')
        df=df[df.flowid.isin(origins)].copy()
        df['ts_us']+=df.flowid.map(origins)
        for fid, group in df.groupby('flowid'):
            flow=aggregate_flow(group,100,'gbps')
            if flow.empty: continue
            t=list(flow.t_s*1000); y=list(flow.bw)
            t.append(t[-1]+.1); y.append(0)
            axes[0].step(t,y,where='post',linewidth=.8,alpha=.7,
                         label=f'{meta["host"]} fid={fid}',picker=4)
            plotted_flows+=1
        curve=aggregate_flow(df,100,'gbps')
        axes[1].step(curve.t_s*1000,curve.bw,where='post',label=meta['host'])
        events=directory/'events.csv'
        if events.exists():
            ev=pd.read_csv(events)
            x=(ev.ts_ns.astype('int64')+meta['clock_offset_ns']-meta['start_ns'])/1e6
            axes[2].scatter(x,ev.win,s=5,label=meta['host'],alpha=.5)
            if sanity:
                axes[3].step(x,ev.bid,where='post',label=meta['host']+' bid')
                axes[3].step(x,ev.datareq,where='post',ls=':',alpha=.7,label=meta['host']+' observed price')
        if sanity:
            from srpt_dl_workload import summarize
            for obj in summarize(directory)[1]:
                if obj['deadline_ns'] is not None:
                    for ax in axes:ax.axvline((obj['deadline_ns']-meta['start_ns'])/1e6,color='black',ls='--',lw=.8)
            axes[3].set_ylabel('Bid / price (credits)');axes[3].legend(fontsize=7)
    axes[0].set_ylabel('Per-flow Gbps')
    axes[0].set_title(f'{plotted_flows} individual flows (click a curve to identify it)')
    selected=axes[0].text(.01,.97,'',transform=axes[0].transAxes,va='top',fontsize=8)
    def identify(event):
        selected.set_text(event.artist.get_label());fig.canvas.draw_idle()
    fig.canvas.mpl_connect('pick_event',identify)
    axes[1].set_ylabel('Sender total Gbps');axes[1].legend()
    axes[2].set_ylabel('Probe WIN / LOSE');axes[-1].set_xlabel('Time from scheduled start (ms)')
    axes[2].set_yticks([0,1]);fig.tight_layout()
    print(f'Plotted {plotted_flows} individual flow curves')
    if show:
        plt.show(block=False)
        plt.pause(.1)
    fig.savefig(out/'timeline.png',dpi=160)
    if show: plt.show()
    plt.close(fig)


def metrics(v):
    return dict(count=len(v),mean_fct_us=sum(r['fct_us'] for r in v)/len(v),p99_fct_us=quantile([r['fct_us'] for r in v],.99),
                mean_normalized_fct=sum(r['normalized_fct'] for r in v)/len(v),p99_normalized_fct=quantile([r['normalized_fct'] for r in v],.99))

def main():
    p=argparse.ArgumentParser(description=__doc__);sub=p.add_subparsers(dest='cmd',required=True)
    g=sub.add_parser('generate');add_distribution_args(g);g.add_argument('--out',type=Path,required=True)
    g.add_argument('--scales',type=float,nargs='+',default=[1,10]);g.add_argument('--loads',type=float,nargs='+',default=[.3,.5,.7]);g.add_argument('--seeds',type=int,nargs='+',default=[1,2,3]);limit=g.add_mutually_exclusive_group(required=True);limit.add_argument('--duration',type=float);limit.add_argument('--flows-per-sender',type=int);g.add_argument('--link-gbps',type=float,default=50)
    r=sub.add_parser('run');r.add_argument('--case',type=Path,required=True);r.add_argument('--host',choices=SENDERS,required=True);r.add_argument('--start-at',required=True);r.add_argument('--mode',choices=['dmart','reno','cubic','dctcp'],default='dmart');r.add_argument('--threads',type=int,default=8,help='Data sockets per flow (default: 8)');r.add_argument('--bwint',type=int,default=100);r.add_argument('--out',type=Path,required=True);r.add_argument('--srpt-table',type=Path);r.add_argument('--deadline-table',type=Path,help='72 us slack-state CSV; trace column 6 selects deadline flows with extra slack in us')
    z=sub.add_parser('analyze');z.add_argument('runs',type=Path,nargs=2);z.add_argument('--out',type=Path,required=True)
    z.add_argument('--rtt-us',type=float,default=40,help='RTT floor for ideal FCT (default 40 us)')
    z.add_argument('--plot',action='store_true',default=True,help='Show and save timeline (default)');z.add_argument('--no-plot',dest='plot',action='store_false');z.add_argument('--save-only',action='store_true',help='Save figure without an interactive window')
    c=sub.add_parser('collect');source=c.add_mutually_exclusive_group(required=True);source.add_argument('--remote-run');source.add_argument('--latest',action='store_true');c.add_argument('--out',type=Path,default=Path('results/latest'))
    a=p.parse_args()
    if a.cmd=='run' and (a.threads<1 or a.bwint<1): raise ValueError('threads and bwint must be positive')
    globals()[a.cmd](a)
if __name__=='__main__':main()
