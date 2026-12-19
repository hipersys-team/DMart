#!/usr/bin/env python3
"""Eight-host mixed-objective replay. --load is aggregate offered traffic divided by one 50Gbps link.
Each sender offers load*50Gbps/8, spread uniformly across the other seven receivers.
"""
import argparse
from argparse import Namespace
from collections import Counter
from decimal import Decimal
import hashlib
import json
import math
import os
from pathlib import Path
import random
import socket
import tempfile
import time
import srpt_experiment as exp

HERE = Path(__file__).resolve().parent
from testbed_hosts import STAR_HOSTS as HOSTS
# Optional: sha256 of the flow_gen binary every host must run (export DMART_FLOW_GEN_SHA256=...).
# Unset, the build is recorded in the manifest but not enforced.
EXPECTED_BUILD = os.environ.get('DMART_FLOW_GEN_SHA256')


def parser():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('start', help='Identical future Unix timestamp on all eight hosts; use 0 with --prepare-only')
    p.add_argument('--host', choices=HOSTS, default=exp.local_host())
    p.add_argument('--flows', type=int, default=1000, help='Flows per sender (1..8191)')
    p.add_argument('--load', type=float, required=True, help='Aggregate traffic / 50Gbps; each sender offers load*50Gbps/8')
    p.add_argument('--scale', type=float, default=10)
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--mode', choices=['dctcp','reno','cubic','dmart'], default='dctcp')
    p.add_argument('--slack-min-us', type=int, default=1000)
    p.add_argument('--slack-max-us', type=int, default=10000)
    p.add_argument('--threads', type=int, choices=[8], default=8)
    p.add_argument('--bwint', type=int, default=100)
    p.add_argument('--srpt-table', type=Path)
    p.add_argument('--deadline-table', type=Path)
    p.add_argument('--out', type=Path)
    p.add_argument('--prepare-only', type=Path, help='Save all eight traces without starting traffic')
    return p


def prepare(a, case):
    cdf = HERE/'websearch_cdf.txt'
    rows = exp.cdf_read(cdf)
    mean = exp.mean_size(rows)*a.scale
    rate = a.load*50e9/(8*mean*len(HOSTS))  # Bits per byte and equal share across senders.
    case.mkdir(parents=True, exist_ok=False)
    meta = dict(kind='star_all_to_all_poisson', objective_mix='srpt_dl',
                load=a.load, load_convention='aggregate traffic divided by one 50Gbps link; each sender offers load/8',
                sender_load=a.load/len(HOSTS), expected_receiver_load=a.load/len(HOSTS),
                link_gbps=50, aggregate_offered_gbps=a.load*50,
                sender_offered_gbps=a.load*50/len(HOSTS), rate_per_sender=rate,
                mean_bytes=mean, scale=a.scale, seed=a.seed, flows_per_sender=a.flows,
                distribution='websearch', cdf_rows=rows,
                cdf_sha256=hashlib.sha256(cdf.read_bytes()).hexdigest(),
                sampling='linear inverse CDF; integer bytes',
                srpt_quantum=max(65536, math.ceil(rows[-1][0]*a.scale/5998)),
                deadline_probability=0.5, objective_assignment='independent Bernoulli per flow, not an exact half split',
                slack_min_us=a.slack_min_us, slack_max_us=a.slack_max_us,
                deadline_slot_us=72, topology_hosts=HOSTS, hosts={},
                required_generator_sha256=EXPECTED_BUILD,
                runner_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                replay_sha256=hashlib.sha256(Path(exp.__file__).read_bytes()).hexdigest())
    for j, (host, ip) in enumerate(HOSTS.items()):
        # Independent streams keep sizes, arrivals and destinations identical across transports.
        arrival, size, dest, objective, slack = [random.Random(f'star-v1:{a.seed}:{host}:{field}')
            for field in ['arrival','size','destination','objective','slack']]
        peers = [v for v in HOSTS.values() if v != ip]
        t = 0.0
        flows = []
        for i in range(a.flows):
            t += arrival.expovariate(rate)
            extra = slack.randint(a.slack_min_us,a.slack_max_us) if objective.random()<0.5 else 0
            flows.append((round(t*1e6),dest.choice(peers),5201,
                          max(1,int(exp.sample(rows,size.random())*a.scale)),j*8191+i+1,extra))
        trace = case/(host+'.csv')
        exp.write_trace(trace, flows)
        deadlines = sum(r[5]>0 for r in flows)
        meta['hosts'][host] = dict(count=len(flows), bytes=sum(r[3] for r in flows),
            last_arrival_us=flows[-1][0], deadline_count=deadlines, srpt_count=len(flows)-deadlines,
            destination_counts=dict(Counter(r[1] for r in flows)),
            sha256=hashlib.sha256(trace.read_bytes()).hexdigest())
    (case/'manifest.json').write_text(json.dumps(meta,indent=2)+'\n')
    return meta


def main():
    p=parser();a=p.parse_args()
    if not (1<=a.flows<=8191 and math.isfinite(a.load) and 0<a.load<=1 and
            math.isfinite(a.scale) and a.scale>0 and 0<a.slack_min_us<=a.slack_max_us and a.bwint>0):
        p.error('Invalid flow count, load, scale, slack, or bandwidth interval')
    if a.prepare_only:
        m=prepare(a,a.prepare_only)
        print(f'Saved all eight traces to {a.prepare_only}; {m["rate_per_sender"]:.3f} flows/s per sender')
        return
    if a.host not in HOSTS:p.error('Specify --host for one of the eight testbed hosts')
    if os.geteuid()!=0:p.error('Run replay with sudo')
    try:
        start=Decimal(a.start)
        if not start.is_finite() or int(start*10**9)<=time.time_ns()+5*10**9:raise ValueError()
    except Exception:p.error('START must be at least five seconds in the future, identical on every host')
    actual=hashlib.sha256((exp.ROOT/'flow_gen').read_bytes()).hexdigest()
    if EXPECTED_BUILD and actual!=EXPECTED_BUILD:p.error(f'Generator build mismatch: {actual}; expected {EXPECTED_BUILD}. Do not mix builds.')
    if a.mode=='dmart':
        if not all(t and t.is_file() for t in [a.srpt_table,a.deadline_table]):p.error('DMart requires explicit --srpt-table and --deadline-table')
    elif a.srpt_table or a.deadline_table:p.error('Bidding tables apply only to DMart')
    if a.out is None:a.out=HERE/'runs'/f'star-mixed-aggregate-load{a.load:g}-scale{a.scale:g}-seed{a.seed}-{a.mode}'
    if a.out.exists():p.error('Output already exists; choose a new --out to preserve previous runs')
    with tempfile.TemporaryDirectory(prefix='dmart-star-') as tmp:
        case=Path(tmp)/'traces';m=prepare(a,case)
        h=m['hosts'][a.host]
        print(f'{a.host}: {a.flows} flows, {h["deadline_count"]} deadline, {h["srpt_count"]} latency; '
              f'{m["rate_per_sender"]:.3f} flows/s, {m["sender_offered_gbps"]:.3f} Gbps per sender. '
              f'All eight senders total {m["aggregate_offered_gbps"]:.3f} Gbps.',flush=True)
        exp.run(Namespace(case=case,host=a.host,start_at=a.start,mode=a.mode,threads=8,
            bwint=a.bwint,out=a.out,srpt_table=a.srpt_table,deadline_table=a.deadline_table))

if __name__=='__main__':main()
