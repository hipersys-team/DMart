#!/usr/bin/env python3
"""Collect a completed eight-host DMart run, fit pooled prices, deploy bidding tables.
Never launches traffic, invokes sudo, or changes host/network configuration.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import shlex
import subprocess
import sys
from star_srpt_dl_test import HOSTS, EXPECTED_BUILD
from srpt_dl_workload import summarize, combined

HERE=Path(__file__).resolve().parent
ROOT=HERE.parent
sys.path.insert(0,str(ROOT))
import bid_dp
import srpt_experiment as exp   # ssh user / remote dir (env TESTBED_USER, TESTBED_REMOTE_DIR)
SSH=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=10']
TABLES=['srpt_bid_strategy_0.csv','dl_bid_strategy_0.csv','policy_manifest.json']
FILES=['experiment_manifest.json','exit_status.json','trace.csv','flow_result.csv','events.csv']

def remote(host, command):
    r=subprocess.run([*SSH,exp._ssh_host(host),command],
        text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    if r.returncode:
        detail = r.stderr.strip() or r.stdout.strip() or 'Remote command returned no diagnostic output'
        raise RuntimeError(f'{host}: {detail} (exit {r.returncode}; command: {command})')
    return r

def parallel(fn):
    with ThreadPoolExecutor(max_workers=8) as pool:return list(pool.map(fn,HOSTS))

def remote_path(value):
    p=Path(value)
    if '..' in p.parts:raise ValueError('Remote path must not contain ..')
    return str(p if p.is_absolute() else Path.home()/exp.REMOTE_DIR/p)

def validate(folder, load):
    reference=None
    for h in HOSTS:
        d=folder/h;m=json.loads((d/'experiment_manifest.json').read_text())
        if json.loads((d/'exit_status.json').read_text())['exit_code']!=0:raise ValueError(f'{h}: failed run')
        if (EXPECTED_BUILD and m['generator_sha256']!=EXPECTED_BUILD) or m['load']!=load or m['mode']!='dmart':
            raise ValueError(f'{h}: wrong build, load, or mode')
        if m.get('topology_hosts')!=HOSTS:raise ValueError(f'{h}: not the eight-host star workload')
        keys=['start_ns','generator_sha256','srpt_table_sha256','deadline_table_sha256',
              'load','seed','scale','flows_per_sender','runner_sha256','replay_sha256',
              'threads','link_gbps','srpt_quantum','slack_min_us','slack_max_us',
              'deadline_probability','load_convention','cdf_sha256']
        settings={k:m[k] for k in keys}
        if reference is None:reference=settings
        if settings!=reference:raise ValueError(f'Mismatched run settings: {h}')
        if m['host']!=h:raise ValueError(f'{h}: wrong host manifest')
        if hashlib.sha256((d/'trace.csv').read_bytes()).hexdigest()!=m['hosts'][h]['sha256']:
            raise ValueError(f'{h}: trace hash mismatch')
        summary,_=summarize(d)
        if summary['expected_flows']!=m['flows_per_sender'] or summary['failed_or_missing']:
            raise ValueError(f'{h}: missing or failed flows')
        if (d/'events.csv').stat().st_size==0:raise ValueError(f'{h}: empty price log')
    (folder/'combined_summary.json').write_text(json.dumps(combined([folder/h for h in HOSTS]),indent=2))
    return reference

def deploy(folder, dest):
    expected=[hashlib.sha256((folder/n).read_bytes()).hexdigest() for n in TABLES]
    # Stage and verify all hosts before replacing the existing policy files.
    token=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%f')
    stage=dest+'/.incoming-'+token
    def stage_one(h):
        remote(h,'mkdir -p '+shlex.quote(stage))
        subprocess.run(['scp','-q',*[str(folder/n) for n in TABLES],f'{exp._ssh_host(h)}:{shlex.quote(stage)}/'],check=True)
        actual=remote(h,'sha256sum '+' '.join(shlex.quote(stage+'/'+n) for n in TABLES)).stdout.splitlines()
        if [line.split()[0] for line in actual]!=expected:raise RuntimeError('Staged policy hash mismatch: '+h)
    parallel(stage_one)
    def install_one(h):
        command=' && '.join('mv -f '+shlex.quote(stage+'/'+n)+' '+shlex.quote(dest+'/'+n) for n in TABLES)
        remote(h,command+' && rmdir '+shlex.quote(stage))
        actual=remote(h,'sha256sum '+' '.join(shlex.quote(dest+'/'+n) for n in TABLES)).stdout.splitlines()
        if [line.split()[0] for line in actual]!=expected:raise RuntimeError('Installed policy hash mismatch: '+h)
        print(h+': existing tables replaced and verified',flush=True)
    parallel(install_one)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--remote-run',required=True,help='Completed run path on every server, e.g. runs/star-cal-load0.3-round0')
    p.add_argument('--load',type=float,required=True,help='Expected recorded load; used to reject the wrong run')
    p.add_argument('--out',type=Path,help='New local output directory (must not already exist)')
    p.add_argument('--remote-tables',required=True,help='Existing POLICY directory on every server; its table files are overwritten')
    p.add_argument('--srpt-w',type=float,default=0.25)
    p.add_argument('--deadline-w',type=float,default=3)
    p.add_argument('--dl-p',type=float,default=bid_dp.DL_P,help='Win-preserves-slack probability; default from dmart_testbed/bid_dp.py')
    a=p.parse_args()
    if not math.isfinite(a.load) or not 0<a.load<=1:p.error('Invalid load')
    if not all(math.isfinite(w) and w>0 for w in [a.srpt_w,a.deadline_w]):p.error('Weights must be finite and positive')
    if not math.isfinite(a.dl_p) or not 0<=a.dl_p<=1:p.error('--dl-p must be between zero and one')
    import numpy, pandas, matplotlib
    tag=datetime.now(timezone.utc).strftime('star-trained-%Y%m%dT%H%M%S%f')+f'-load{a.load:g}'
    out=(a.out or HERE/'results'/tag).resolve();out.mkdir(parents=True,exist_ok=False)
    source=remote_path(a.remote_run);dest=remote_path(a.remote_tables)
    (out/'training_config.json').write_text(json.dumps({**vars(a),'out':str(out),'remote_source':source,'remote_destination':dest},indent=2,default=str))
    data=out/'collected';data.mkdir()
    def collect(h):
        # Require completion before copying. Never read a still-running experiment.
        completion = source+'/exit_status.json'
        message = 'Missing completion file: '+completion+'. Check --remote-run against the actual --out used on the servers, and ensure the run finished.'
        remote(h, 'test -f '+shlex.quote(completion)+' || { printf \'%s\\n\' '+shlex.quote(message)+' >&2; exit 1; }')
        d=data/h;d.mkdir()
        command='cd '+shlex.quote(source)+' && tar czf - '+' '.join(FILES)
        proc=subprocess.Popen([*SSH,exp._ssh_host(h),command],stdout=subprocess.PIPE)
        result=subprocess.run(['tar','xzf','-','-C',str(d)],stdin=proc.stdout)
        proc.stdout.close()
        if proc.wait() or result.returncode:raise RuntimeError('Collection failed: '+h)
        print(h+': completed run copied',flush=True)
    parallel(collect)
    settings=validate(data,a.load)
    if settings['link_gbps']!=50 or settings['srpt_quantum']!=65536:
        raise ValueError('This solver configuration requires 50Gbps and a 65536-byte SRPT quantum')
    model=out/'policies'
    subprocess.run([sys.executable,str(ROOT/'plot_bid.py'),'--events',*[str(data/h/'events.csv') for h in HOSTS],'--out',str(model)],check=True)
    # Cover the entire configured flow-size distribution, not only observed maxima.
    m=json.loads((data/next(iter(HOSTS))/'experiment_manifest.json').read_text())
    max_bytes=math.ceil(max(r[0] for r in m['cdf_rows'])*m['scale'])
    states=max(6000,math.ceil(max_bytes/65536)+1)
    if states>65536:raise ValueError('Policy exceeds runtime state capacity')
    slack=max(10080,math.ceil(settings['slack_max_us']/72)*72)
    subprocess.run([sys.executable,str(ROOT/'bid_dp.py'),'--cdf',str(model/'price_cdf.csv'),'--out',str(model),
        '--srpt-w',str(a.srpt_w),'--deadline-w',str(a.deadline_w),'--epsilon','0.9','--dl-p',str(a.dl_p),
        '--states',str(states),'--quantum-bytes','65536','--slot-us','72','--link-gbps','50',
        '--max-flow-bytes',str(max_bytes),'--max-slack-us',str(slack)],check=True)
    deploy(model,dest)
    (out/'completed.json').write_text(json.dumps({'remote_policy_directory':dest,'source':source},indent=2))
    print('\nComplete. Local data and policies:',out)
    print('Use these arguments in your next manually launched run:')
    print('--srpt-table '+dest+'/'+TABLES[0]+' \\\n  --deadline-table '+dest+'/'+TABLES[1])

if __name__=='__main__':main()
