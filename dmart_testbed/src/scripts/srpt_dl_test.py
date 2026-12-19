#!/usr/bin/env python3
"""Two-flow sanity test or reproducible mixed SRPT/deadline Poisson workload."""
import argparse,json,os,socket,tempfile
from argparse import Namespace
from pathlib import Path
import srpt_experiment as exp
from srpt_dl_workload import assign
HERE=Path(__file__).resolve().parent

def parser():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('case',choices=['sanity','poisson']);p.add_argument('start',help='Same future Unix timestamp on both senders; ignored with --prepare-only')
    p.add_argument('--host',choices=exp.SENDERS,default=exp.local_host())
    p.add_argument('--flows',type=int,default=1000,help='Flows per sender in Poisson mode')
    p.add_argument('--load',type=float,default=.3);p.add_argument('--scale',type=float,default=10);p.add_argument('--seed',type=int,default=1)
    exp.add_distribution_args(p)
    p.add_argument('--deadline-fraction',type=float,default=.5);p.add_argument('--slack-min-us',type=int,default=200);p.add_argument('--slack-max-us',type=int,default=1000)
    p.add_argument('--srpt-bytes',type=int,default=100000000);p.add_argument('--deadline-bytes',type=int,default=1000000)
    p.add_argument('--offset-us',type=int,default=1000,help='Sanity: deadline arrival on the second sender relative to SRPT on the first')
    p.add_argument('--slack-us',type=int,default=1000,help='Sanity: deadline extra slack')
    p.add_argument('--mode',choices=['dmart','reno','cubic','dctcp'],default='dmart');p.add_argument('--threads',type=int,default=8);p.add_argument('--bwint',type=int,default=100)
    p.add_argument('--table-dir',type=Path,help='Directory containing both strategy CSVs, e.g. bid_tables/reviewed')
    p.add_argument('--srpt-table',type=Path,default=HERE/'bid_tables/market30_dp/srpt_bid_strategy_0.csv')
    p.add_argument('--deadline-table',type=Path,default=HERE/'bid_tables/market30_dp/dl_bid_strategy_0.csv')
    p.add_argument('--out',type=Path);p.add_argument('--prepare-only',type=Path,help='Write reproducible traces without sudo or traffic')
    return p

def prepare(a,root):
    if a.case=='poisson':
        exp.generate(Namespace(cdf=a.cdf,distribution=a.distribution,out=root,flows_per_sender=a.flows,duration=None,loads=[a.load],scales=[a.scale],seeds=[a.seed],link_gbps=50))
        case=root/f'poisson_s{a.scale:g}_l{a.load:g}_seed{a.seed}'
        assign(case,a.deadline_fraction,a.slack_min_us,a.slack_max_us,a.seed)
    else:
        case=root/'sanity';case.mkdir(parents=True)
        s0,s1=exp.SENDERS[0],exp.SENDERS[1]
        exp.write_trace(case/(s0+'.csv'),[(0,exp.RECEIVER_OF[s0],5201,a.srpt_bytes,1,0)])
        exp.write_trace(case/(s1+'.csv'),[(a.offset_us,exp.RECEIVER_OF[s1],5201,a.deadline_bytes,32768,a.slack_us)])
        meta=dict(kind='srpt_dl_sanity',objective_mix='srpt_dl',link_gbps=50,srpt_quantum=65536,deadline_slot_us=72,srpt_bytes=a.srpt_bytes,deadline_bytes=a.deadline_bytes,offset_us=a.offset_us,slack_us=a.slack_us)
        (case/'manifest.json').write_text(json.dumps(meta,indent=2))
    return case

def main(argv=None):
    p=parser();a=p.parse_args(argv)
    if a.table_dir:
        a.srpt_table=a.table_dir/'srpt_bid_strategy_0.csv';a.deadline_table=a.table_dir/'dl_bid_strategy_0.csv'
    if a.threads!=8:p.error('Use eight data connections for every transport in this experiment')
    if not 0<=a.deadline_fraction<=1 or not 0<a.slack_min_us<=a.slack_max_us or min(a.srpt_bytes,a.deadline_bytes,a.slack_us,a.bwint)<=0 or a.offset_us<0:p.error('Invalid sizes, offset, slack or fraction')
    if a.prepare_only:
        print('Prepared:',prepare(a,a.prepare_only));return
    if a.host not in exp.SENDERS:p.error('Specify --host (one of %s)' % ' '.join(exp.SENDERS))
    if os.geteuid()!=0:p.error('Run with sudo; leave bid_loader running in its other terminal')
    if a.mode=='dmart':
        for file in [a.srpt_table,a.deadline_table]:
            if not file.is_file():p.error(f'Table missing: {file}')
    if a.out is None:
        tag='sanity' if a.case=='sanity' else f'poisson{a.flows}-{a.distribution}-load{a.load*100:g}-scale{a.scale:g}-seed{a.seed}'
        a.out=HERE/'runs'/f'srpt_dl-{tag}-{a.mode}'
    with tempfile.TemporaryDirectory(prefix='srpt-dl-') as tmp:
        case=prepare(a,Path(tmp)/'traces')
        if a.mode=='dmart':
            from srpt_dl_workload import initial_policy_check
            initial_policy_check(case/(a.host+'.csv'),a.deadline_table)
        print(f'{a.host}: {a.case}, {a.mode}, 8 connections/flow, results={a.out}',flush=True)
        exp.run(Namespace(case=case,host=a.host,start_at=a.start,mode=a.mode,threads=8,bwint=a.bwint,out=a.out,srpt_table=a.srpt_table if a.mode=='dmart' else None,deadline_table=a.deadline_table if a.mode=='dmart' else None))
if __name__=='__main__':main()
