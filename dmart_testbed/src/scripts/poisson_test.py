#!/usr/bin/env python3
"""Generate a private reproducible trace set and replay this sender's trace."""
import argparse
import json
import math
import os
import socket
import tempfile
import time
from argparse import Namespace
from decimal import Decimal, InvalidOperation
from pathlib import Path
import srpt_experiment as experiment

HERE = Path(__file__).resolve().parent

def parse_args(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('flows', type=int, help='Number of flows per sender')
    p.add_argument('start', help='Shared future Unix epoch in seconds')
    p.add_argument('--load', type=float, default=.3, help='Total bottleneck load (default .3)')
    p.add_argument('--mode', choices=['dmart', 'reno', 'cubic', 'dctcp'], default='dmart')
    p.add_argument('--scale', type=float, default=1)
    experiment.add_distribution_args(p)
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--threads', type=int, default=8)
    p.add_argument('--bwint', type=int, default=100)
    p.add_argument('--host', choices=experiment.SENDERS, default=experiment.local_host())
    p.add_argument('--out', type=Path)
    p.add_argument('--srpt-table', type=Path, help='Two-column SRPT CSV; loaded once before bidding')
    p.add_argument('--deadline-table', type=Path, help='Load a 72 us deadline table; generated SRPT-only traces remain SRPT')
    a = p.parse_args(argv)
    if not 1 <= a.flows <= 32767: p.error('flows must be between 1 and 32767')
    if not math.isfinite(a.load) or not 0 < a.load < 1: p.error('--load must be between 0 and 1')
    if not math.isfinite(a.scale) or a.scale <= 0: p.error('--scale must be positive')
    if a.threads < 1 or a.bwint < 1: p.error('--threads and --bwint must be positive')
    try:
        start = Decimal(a.start)
        if not start.is_finite(): raise ValueError()
        if int(start*1000000000) <= time.time_ns()+2000000000:
            p.error('START must be at least 2 seconds in the future; use the same value on both senders')
    except (InvalidOperation, ValueError, OverflowError): p.error('START must be a finite Unix epoch in seconds')
    a.host = a.host or socket.gethostname().split('.')[0]
    if a.host not in experiment.SENDERS: p.error('Cannot detect sender; specify --host (one of %s)' % ' '.join(experiment.SENDERS))
    try: experiment.cdf_read(experiment.distribution_path(a))
    except (OSError, ValueError) as e: p.error(str(e))
    distribution_tag = ('custom-' + experiment.hashlib.sha256(a.cdf.read_bytes()).hexdigest()[:12]) if a.cdf else a.distribution
    if a.srpt_table and a.mode!='dmart': p.error('--srpt-table requires --mode dmart')
    if a.srpt_table and not a.srpt_table.is_file(): p.error('SRPT table not found')
    if a.deadline_table and (a.mode!='dmart' or not a.deadline_table.is_file()): p.error('--deadline-table requires DMart and an existing CSV')
    default_out = a.out is None
    if default_out:
        a.out = HERE/'runs'/f'poisson{a.flows}-{distribution_tag}-load{a.load*100:g}-scale{a.scale:g}-seed{a.seed}-{a.mode}'
    if a.srpt_table and default_out:
        a.out=a.out.with_name(a.out.name+'-table-'+experiment.hashlib.sha256(a.srpt_table.read_bytes()).hexdigest()[:12])
    return a

def main(argv=None):
    a = parse_args(argv)
    if os.geteuid() != 0: raise SystemExit('Run with sudo (the replay/logger need access to pinned BPF maps).')
    # Generation uses private temporary storage; the runner preserves the
    # actual host trace and manifest in its output before this is removed.
    with tempfile.TemporaryDirectory(prefix='dmart-poisson-') as tmp:
        root = Path(tmp)/'traces'
        experiment.generate(Namespace(cdf=a.cdf, distribution=a.distribution, out=root,
            flows_per_sender=a.flows, duration=None, loads=[a.load],
            scales=[a.scale], seeds=[a.seed], link_gbps=50))
        case = root/f'poisson_s{a.scale:g}_l{a.load:g}_seed{a.seed}'
        m = json.loads((case/'manifest.json').read_text())
        print(f'{a.host}: {a.flows} flows, total load={a.load:g}, mode={a.mode}, scale={a.scale:g}, seed={a.seed}', flush=True)
        print(f'Distribution: {m["distribution"]}; mean size after scaling: {m["mean_bytes"]:,.0f} bytes', flush=True)
        print(f'Arrival rate per sender: {m["rate_per_sender"]:.2f} flows/s; data threads per flow: {a.threads}', flush=True)
        print(f'Shared start: {a.start}; output: {a.out}', flush=True)
        experiment.run(Namespace(case=case,host=a.host,start_at=a.start,
            mode=a.mode,threads=a.threads,bwint=a.bwint,out=a.out,srpt_table=a.srpt_table,deadline_table=a.deadline_table))

if __name__ == '__main__': main()
