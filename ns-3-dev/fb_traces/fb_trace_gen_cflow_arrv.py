#!/usr/bin/env python3
"""
Generate coflow_arrv.txt from the FB2010-1Hr-150-0 coflow benchmark trace.

Trace semantics
---------------
  Line format:  <Coflow ID> <Arrival ms> <#Mappers> <mapper locs...>
                <#Reducers> <loc:shuffle_MB> ...
  "loc:shuffle_MB" means reducer at 'loc' receives 'shuffle_MB' MB in
  total from ALL mappers combined.

Mapper assumption
-----------------
  Each mapper contributes equally to each reducer:
    flow(mapper_m → reducer_r) = reducer_r_size_MB / M
  where M = number of unique mapper hosts after rack→host mapping.

Per-reducer cap
---------------
  If a reducer's total incoming data exceeds MAX_REDUCER_MB (50 MB),
  it is capped to MAX_REDUCER_MB before dividing among mappers.
  This keeps per-flow sizes tractable without distorting relative sizes
  among reducers in the same coflow.

Global flow-size scale
----------------------
  After building all flows across all coflows:
    size_scale = min(1, MAX_FLOW_MB / max_raw_flow)
  so the single largest flow is at most MAX_FLOW_MB (default 5 MB).
  All flows are multiplied by size_scale uniformly.

Load adjustment
---------------
  arrival_scale = current_load / target_load
  Compressing the timeline (arrival_scale < 1) raises the load.

Output format (space-separated):
  <coflow_id> <arrival_ms> <num_flows> <src1> <dst1> <size_MB1> ...

Usage:
  python3 fb_traces/fb_trace_gen_cflow_arrv.py <target_load> [max_coflows]

  target_load : desired network load as a fraction in (0, 1]
                e.g. 0.5 = 50%,  0.7 = 70%  — do NOT pass a percentage like 50
  max_coflows : (optional) cap on number of coflows to emit; defaults to all.
"""

import sys
import os
import math

TRACE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "FB2010-1Hr-150-0.txt")
# written to the current directory (the ns-3 root when driven by run_coflow_trace.sh)
OUTPUT_FILE = os.path.join(os.getcwd(), "coflow_arrv.txt")

NUM_HOSTS        = 144
LINK_GBPS        = 50
LINK_MBPS        = LINK_GBPS * 1e9 / 8 / 1e6   # 6250.0 MB/s (SI)
TRACE_DURATION   = 3600.0                         # seconds
MAX_REDUCER_MB   = 50.0   # cap on each reducer's total incoming data (MB)
MAX_FLOW_MB      = 5.0    # global per-flow cap via uniform scale


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def map_host(rack_id: int) -> int:
    """Map a rack-level ID (0-149) to a host ID in [0, NUM_HOSTS-1]."""
    return rack_id % NUM_HOSTS


def parse_trace(filename: str):
    """
    Return a list of coflow dicts:
        {
            'id'          : int,
            'arrival_ms'  : float,
            'mapper_locs' : list[int],          # rack IDs
            'reducer_info': dict[int, float],   # host_id -> total_shuffle_MB
        }
    """
    coflows = []
    with open(filename) as fh:
        fh.readline()  # skip header

        for raw in fh:
            parts = raw.strip().split()
            if not parts:
                continue

            i = 0
            coflow_id  = int(parts[i]);   i += 1
            arrival_ms = float(parts[i]); i += 1

            num_mappers = int(parts[i]); i += 1
            mapper_locs = [int(parts[i + k]) for k in range(num_mappers)]
            i += num_mappers

            num_reducers = int(parts[i]); i += 1
            reducer_info: dict[int, float] = {}
            for k in range(num_reducers):
                loc_str, size_str = parts[i + k].split(':')
                loc  = int(loc_str)
                size = float(size_str)
                reducer_info[loc] = reducer_info.get(loc, 0.0) + size
            i += num_reducers

            coflows.append({
                'id'          : coflow_id,
                'arrival_ms'  : arrival_ms,
                'mapper_locs' : mapper_locs,
                'reducer_info': reducer_info,
            })

    return coflows


def build_flows(coflow: dict) -> list[tuple[int, int, float]]:
    """
    Return (src_host, dst_host, size_MB) tuples.

    For each reducer r with total incoming size S_r (capped at MAX_REDUCER_MB):
      each mapper sends S_r / M  MB to r  (M = unique mapper hosts).
    Self-flows are dropped.
    """
    # unique mapper hosts after rack→host mapping
    mapper_hosts: list[int] = sorted(
        set(map_host(r) for r in coflow['mapper_locs'])
    )

    # merge reducers that collide onto the same host after rack→host mapping
    scaled_reducers: dict[int, float] = {}
    for rack, size in coflow['reducer_info'].items():
        h = map_host(rack)
        scaled_reducers[h] = scaled_reducers.get(h, 0.0) + size

    if not mapper_hosts or not scaled_reducers:
        return []

    M = len(mapper_hosts)

    flows: list[tuple[int, int, float]] = []
    for dst, total_size in scaled_reducers.items():
        # cap this reducer's total incoming data
        capped_size = min(total_size, MAX_REDUCER_MB)
        # each mapper's contribution to this reducer
        per_mapper_size = capped_size / M
        for src in mapper_hosts:
            if src != dst:
                flows.append((src, dst, per_mapper_size))

    return flows


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main():
    if len(sys.argv) < 2 or len(sys.argv) > 3:
        print(f"Usage: {sys.argv[0]} <target_load> [max_coflows]")
        print("  target_load : desired network load as a fraction in (0, 1]")
        print("                e.g. 0.5 = 50%,  0.7 = 70%  (NOT a percentage)")
        print("  max_coflows : (optional) cap on number of coflows to emit")
        sys.exit(1)

    target_load = float(sys.argv[1])
    if not (0 < target_load <= 1.0):
        print(f"ERROR: target_load must be a fraction in (0, 1], got {target_load}")
        print("       e.g. use 0.5 for 50% load, NOT 50")
        sys.exit(1)

    max_coflows = int(sys.argv[2]) if len(sys.argv) == 3 else math.inf

    # -- parse --
    print(f"Parsing trace: {TRACE_FILE}")
    coflows = parse_trace(TRACE_FILE)
    print(f"  {len(coflows)} coflows parsed")

    # -- clamp to max_coflows --
    original_count = len(coflows)
    limit = min(max_coflows, original_count)
    coflows = coflows[:limit]
    if limit < original_count:
        print(f"  Using first {limit} of {original_count} coflows")

    # -- build all flows; find raw max flow and total traffic --
    all_flows: list[list[tuple[int, int, float]]] = []
    max_flow_raw = 0.0
    raw_total_MB = 0.0
    for cf in coflows:
        flist = build_flows(cf)
        all_flows.append(flist)
        for _s, _d, sz in flist:
            raw_total_MB += sz
            max_flow_raw  = max(max_flow_raw, sz)

    # -- global size scale so max flow ≤ MAX_FLOW_MB --
    size_scale       = min(1.0, MAX_FLOW_MB / max_flow_raw) if max_flow_raw > 0 else 1.0
    total_traffic_MB = raw_total_MB * size_scale
    max_flow_out     = max_flow_raw * size_scale

    # Divide by 2: each flow occupies a sender uplink AND a receiver downlink.
    total_capacity_MB = NUM_HOSTS * LINK_MBPS * TRACE_DURATION / 2
    current_load      = total_traffic_MB / total_capacity_MB

    print(f"\nTrace statistics (first {limit} coflows):")
    print(f"  Per-reducer cap    : {MAX_REDUCER_MB:.0f} MB incoming per reducer")
    print(f"  Max raw flow       : {max_flow_raw:>14,.6f} MB  (= capped_reducer / M)")
    print(f"  Size scale         : {size_scale:.6f}  (largest flow → {max_flow_out:.6f} MB ≤ {MAX_FLOW_MB:.1f} MB)")
    print(f"  Total traffic      : {total_traffic_MB:>14,.2f} MB  (after size scale)")
    print(f"  Network capacity   : {total_capacity_MB:>14,.2f} MB"
          f"  ({NUM_HOSTS} hosts × {LINK_GBPS} Gbps × {TRACE_DURATION:.0f} s / 2)")
    print(f"  Current load       : {current_load:.6f}  ({current_load*100:.3f} %)")
    print(f"  Target load        : {target_load:.6f}  ({target_load*100:.3f} %)")

    arrival_scale = current_load / target_load
    print(f"  Arrival time scale : {arrival_scale:.6f}"
          f"  ({'compress' if arrival_scale < 1 else 'stretch'} timeline)")

    # -- generate output --
    skipped = 0
    written = 0
    with open(OUTPUT_FILE, 'w') as out:
        for cf, flows in zip(coflows, all_flows):
            if not flows:
                skipped += 1
                continue

            arrival_scaled = cf['arrival_ms'] * arrival_scale
            parts = [
                str(cf['id']),
                f"{arrival_scaled:.3f}",
                str(len(flows)),
            ]
            for src, dst, size in flows:
                parts.append(str(src))
                parts.append(str(dst))
                parts.append(f"{size * size_scale:.6f}")

            out.write(" ".join(parts) + "\n")
            written += 1

    print(f"\nOutput: {OUTPUT_FILE}")
    print(f"  Coflows written  : {written}")
    print(f"  Coflows skipped  : {skipped}  (no valid flows after scaling)")


if __name__ == "__main__":
    main()
