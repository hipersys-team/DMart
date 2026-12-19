#!/usr/bin/env python3
"""Parse the as-run record files of the multi-epoch paper experiments.

The records (experiments/fig10/paper_run/drift_runs_*.txt,
experiments/fig15/paper_run/drift_record_random.txt) are
terminal transcripts: per epoch an "EPOCH - k" or "seed=... load=..." header,
then one "<SCHEME> ************" section per scheme with the simulator's
summary lines. This module turns them into
    {scheme_key: {epoch: {avg_norm_fct, pct_met, p95_bw, avg_norm_cct, ...}}}
so the plot scripts can overlay the paper's own numbers on new runs.
"""
import re

SECTION = {
    'MARKET': 'dmart_fifo', 'MARKET(PIFO)': 'dmart_prio', 'MARKET (PIFO)': 'dmart_prio', 'Market': 'dmart_fifo',
    'HOMA': 'homa', 'NDP': 'ndp', 'DCTCP': 'dctcp', 'PFABRIC': 'pfabric', 'Reno': 'reno', 'RENO': 'reno',
    'Sincronia (ns3)': 'sincronia', 'Sincronia flowsim': 'sincronia_flowsim', 'D2TCP': 'd2tcp', 'Priority': 'pq',
}
RX = {
    'avg_norm_fct': re.compile(r'Noted SRPT flows : (\d+) Average FCT : ([-\d.e+]+) Normalized : ([-\d.e+]+)'),
    'pct_met': re.compile(r'Noted deadli[mn]e flows : (\d+) Deadlines met : (\d+) Percentage met : ([-\d.e+]+)'),
    'bw': re.compile(r'Noted throughput flows : (\d+) Tail min bw : ([-\d.e+]+)(?: % below min bw : ([-\d.e+]+))?(?: 95th percentile bw : ([-\d.e+]+))?'),
    'avg_norm_cct': re.compile(r'Total coflows : (\d+) Average CCT : ([-\d.e+]+) Normalized : ([-\d.e+]+)'),
}
PRICE = re.compile(r'^\s*([\d.]+)\s*$')


def parse(path):
    out, epoch, scheme, expect_price = {}, 0, None, False
    prices = {}
    with open(path, errors='replace') as f:
        for line in f:
            line = line.rstrip('\n')
            m = re.match(r'EPOCH - (\d+)', line) or re.match(r'seed=(\d+) ', line)
            if m:
                epoch = int(m.group(1)); scheme = None; continue
            m = re.match(r'^(.*?)\s*\*{6,}', line)
            if m and m.group(1).strip() in SECTION:
                scheme = SECTION[m.group(1).strip()]; continue
            if line.startswith('Average Price'):
                expect_price = True; continue
            if expect_price:
                expect_price = False
                m = PRICE.match(line)
                if m:
                    prices.setdefault(epoch, []).append(float(m.group(1)))
                continue
            if scheme is None:
                continue
            d = out.setdefault(scheme, {}).setdefault(epoch, {})
            m = RX['avg_norm_fct'].search(line)
            if m:
                d['n_srpt'], d['avg_fct_us'], d['avg_norm_fct'] = int(m.group(1)), float(m.group(2)), float(m.group(3)); continue
            m = RX['pct_met'].search(line)
            if m:
                d['n_dl'], d['pct_met'] = int(m.group(1)), float(m.group(3)); d['deadline_miss_pct'] = 100 - d['pct_met']; continue
            m = RX['bw'].search(line)
            if m:
                d['tail_min_bw'] = float(m.group(2))
                if m.group(4) is not None:
                    d['p95_bw'] = float(m.group(4))
                continue
            m = RX['avg_norm_cct'].search(line)
            if m:
                d['n_cf'], d['avg_cct_us'], d['avg_norm_cct'] = int(m.group(1)), float(m.group(2)), float(m.group(3)); continue
    if prices:
        out['_avg_price'] = {k: v[-1] for k, v in prices.items()}
    return out


if __name__ == '__main__':
    import json
    import sys
    print(json.dumps(parse(sys.argv[1]), indent=1, sort_keys=True)[:4000])
