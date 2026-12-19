#!/usr/bin/env bash
# Shared helpers for the DMart experiment runners (experiments/fig*/run.sh).
#
# Design: every experiment runs inside an isolated *job directory* that holds
# its own copy of the bidding-policy tables (src/internet/model/*.csv), the
# global price CDF (ewma_bid_cdf.txt), the flow-size CDFs and the policy
# scripts. The ns-3 binaries are shared (built once in ns-3-dev/build) and are
# started with the job directory as working directory, because the simulator
# and TcpSocketBase resolve all data files relative to the cwd. This lets
# several jobs (loads, schemes, epochs) run in parallel on one machine without
# clobbering each other's market state or traces.
#
# Usage from a runner:
#   source "$(dirname "$0")/../lib/common.sh"
#   job=$(mkjob "$OUT/load0.5")
#   run_sim "$job" pfabric_l0.5 testflow-ndp pfabric --load=0.5 --seed=4 ...
#   run_market_point "$job" l0.5 testflow-ndp 4 3 0.5 --load=0.5 ...
#
# Environment knobs:
#   PYTHON      python interpreter (default python3; needs numpy/scipy/matplotlib)
#   NS3_BUILD   ns-3 build directory (default ns-3-dev/build)
#   DMART_JOBS  max concurrent background simulations in one runner (default: nproc)
#   DMART_BID_DP  path of an alternative scripts/bid_dp.py to fit the policies with (default: the tree's)

set -uo pipefail

LIB_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ART_ROOT=$(cd "$LIB_DIR/../.." && pwd)
NS3_ROOT="$ART_ROOT/ns-3-dev"
# python: $PYTHON if set, else the first interpreter on PATH that has numpy
# (macOS often has a bare python3 next to a python3.x with the packages)
if [ -n "${PYTHON:-}" ]; then PY=$PYTHON; else
    PY=python3
    for c in python3 python3.13 python3.12 python3.11 python3.10 python3.9 python3.8; do
        if command -v "$c" >/dev/null 2>&1 && "$c" -c 'import numpy, scipy' >/dev/null 2>&1; then PY=$c; break; fi
    done
fi
NS3_BUILD=${NS3_BUILD:-$NS3_ROOT/build}
BIN_PREFIX="$NS3_BUILD/scratch/ns3-dev-market-simulator-fattree-"
BIN_SUFFIX="-default"
SEED_STATE="$ART_ROOT/experiments/seed_state"
export MPLBACKEND=Agg
DMART_JOBS=${DMART_JOBS:-$( (nproc 2>/dev/null || sysctl -n hw.ncpu) )}

# ---- scheme name -> simulator command-line -------------------------------
# test_type ids are shared by all market-simulator-fattree-*.cc programs.
# scheme_args SCHEME [SIM]: the older simulators (workloaddrift, coflow-trace,
# mixedsrptfair) have no --queue_type and no Homa/NDP/ExpressPass.
scheme_args() {
    local old=0
    case "${2:-}" in workloaddrift|coflow-trace|mixedsrptfair) old=1 ;; esac
    if [ $old = 1 ]; then
        case "$1" in
            dmart_prio|homa|xpass|ndp) echo "scheme $1 is not available in simulator $2" >&2; return 1 ;;
            dmart_fifo) echo "--test_type=2"; return 0 ;;
        esac
    fi
    case "$1" in
        reno)        echo "--test_type=0" ;;
        pfabric)     echo "--test_type=1" ;;
        dmart_fifo)  echo "--test_type=2 --queue_type=0" ;;
        dmart_prio)  echo "--test_type=2 --queue_type=1" ;;
        d2tcp)       echo "--test_type=3" ;;
        dctcp)       echo "--test_type=4" ;;
        pq)          echo "--test_type=5" ;;   # pFabric with 8 priority levels (needs priority_thresholds.txt)
        sincronia)   echo "--test_type=6" ;;   # needs cflow_order.csv in the job dir
        homa)        echo "--test_type=7" ;;
        xpass)       echo "--test_type=8" ;;   # ExpressPass
        ndp)         echo "--test_type=9" ;;
        *) echo "unknown scheme: $1" >&2; return 1 ;;
    esac
}

# Older simulators (workloaddrift, coflow-trace, mixedsrptfair) have no
# --queue_type / Homa / NDP; callers must not ask for those schemes there.

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }

ensure_built() {
    local sim=$1
    if [ ! -x "${BIN_PREFIX}${sim}${BIN_SUFFIX}" ]; then
        log "building ns-3 (first time only, 10-30 min)..."
        (cd "$NS3_ROOT" && ./ns3 configure -d default --disable-examples --disable-tests >/dev/null && ./ns3 build) || {
            echo "ns-3 build failed" >&2; return 1; }
    fi
}

# ---- job directories ------------------------------------------------------
# mkjob DIR : create (or reuse) an isolated working directory. Prints DIR.
mkjob() {
    local job=$1
    mkdir -p "$job/src/internet/model" "$job/logs" "$job/traces"
    job=$(cd "$job" && pwd -P)   # absolute: run_sim cd-s into it and passes paths to the simulator
    cp -R "$NS3_ROOT/CDF" "$job/" 2>/dev/null || true
    # policy scripts (copied, not linked: SLO mode rewrites scripts/slo_targets.csv)
    rm -rf "$job/scripts"; mkdir -p "$job/scripts"
    cp "$NS3_ROOT"/scripts/*.py "$NS3_ROOT"/scripts/*.csv "$job/scripts/" 2>/dev/null || true
    # DMART_BID_DP=/path/to/bid_dp.py : use another fitter version (e.g. the one a paper run used)
    [ -n "${DMART_BID_DP:-}" ] && cp "$DMART_BID_DP" "$job/scripts/bid_dp.py"
    cp "$NS3_ROOT/get_thresh.py" "$job/"
    # default bidding policies (slo id 0/1) + the CDF table the EDF predictor insists on
    for f in dl_bid_strategy_0 dl_bid_strategy_1 srpt_bid_strategy_0 srpt_bid_strategy_1 fair_bid_strategy_0 fair_bid_strategy_1; do
        [ -f "$job/src/internet/model/$f.csv" ] || cp "$SEED_STATE/policies/$f.csv" "$job/src/internet/model/"
    done
    cp "$SEED_STATE/policies/random_bidcdf.txt" "$job/src/internet/model/"
    # the simulators unconditionally load cflow_order.csv (Sincronia flow order);
    # give non-Sincronia runs a placeholder so they start
    [ -f "$job/cflow_order.csv" ] || cp "$SEED_STATE/cflow_order_placeholder.csv" "$job/cflow_order.csv"
    # pFabric-style priority thresholds (TcpLinuxReno loads them for the pFabric /
    # PQ baselines); the PQ runner regenerates them from the pFabric flow sizes
    [ -f "$job/priority_thresholds.txt" ] || cp "$SEED_STATE/priority_thresholds.txt" "$job/priority_thresholds.txt"
    # market price signature: start from the shipped warm state unless the job already has one
    [ -f "$job/ewma_bid_cdf.txt" ] || cp "$SEED_STATE/ewma_bid_cdf.txt" "$job/"
    echo "$job"
}

# ---- running one simulation ----------------------------------------------
# run_sim JOB NAME SIM SCHEME [sim args...]
#   SIM is the simulator suffix: testflow-ndp | homogennous_deadline_srpt_mix |
#   workloaddrift | coflow-trace | mixedsrptfair.
#   Writes JOB/logs/NAME.log (stdout+stderr), JOB/logs/NAME.json (metrics from
#   scripts/parse_run.py), JOB/traces/NAME/ (AITraces etc.) and appends a line
#   to JOB/logs/runs.jsonl with the command and wall-clock time.
run_sim() {
    local job=$1 name=$2 sim=$3 scheme=$4; shift 4
    local bin="${BIN_PREFIX}${sim}${BIN_SUFFIX}"
    [ -x "$bin" ] || ensure_built "$sim" || return 1
    local outdir="$job/traces/$name"
    rm -rf "$outdir"
    local sargs; sargs=$(scheme_args "$scheme" "$sim") || return 1
    local t0=$SECONDS
    log "start $name  ($scheme $*)"
    ( cd "$job" && \
      LD_LIBRARY_PATH="$NS3_BUILD/lib:${LD_LIBRARY_PATH:-}" \
      DYLD_LIBRARY_PATH="$NS3_BUILD/lib:${DYLD_LIBRARY_PATH:-}" \
      "$bin" $sargs "$@" --outdir="$outdir" --traces=0 ) > "$job/logs/$name.log" 2>&1
    local rc=$?
    local dt=$((SECONDS - t0))
    if [ $rc -ne 0 ]; then
        log "FAILED $name rc=$rc after ${dt}s (see $job/logs/$name.log)"
        return $rc
    fi
    "$PY" "$NS3_ROOT/scripts/parse_run.py" "$job/logs/$name.log" --label "$name" --json "$job/logs/$name.json" >/dev/null 2>&1 || true
    printf '{"name":"%s","scheme":"%s","sim":"%s","args":"%s","wall_s":%d}\n' "$name" "$scheme" "$sim" "$*" "$dt" >> "$job/logs/runs.jsonl"
    log "done  $name in ${dt}s"
}

# ---- the DMart market loop ------------------------------------------------
# update_policies JOB TRACE_DIR [GAMMA]
#   1. scripts/plot_bid.py : fold the clearing prices observed in TRACE_DIR
#      (AITraces/maxbid-*.dat) into the global price CDF ewma_bid_cdf.txt with
#      EWMA weight GAMMA (paper: 0.5; the Fig 10 runs used 0.75).
#   2. scripts/bid_dp.py --mode default : re-solve the three bidding policies
#   3. copy the SRPT table to slot 1: the coflow (SEBF) bidder reads srpt_bid_strategy_1.csv
#      (the paper runs re-fitted slot 1 with the same penalty after every round)
#      (deadline DP, SRPT renewal equation, min-bandwidth value iteration)
#      against the new CDF and write the slo-id-0 tables that TcpMarket loads.
update_policies() {
    local job=$1 tr=$2 gamma=${3:-0.5}
    ( cd "$job" && "$PY" scripts/plot_bid.py 0 1 --results "$tr" --gamma "$gamma" \
        && "$PY" scripts/bid_dp.py --mode default --outdir src/internet/model \
        && cp src/internet/model/srpt_bid_strategy_0.csv src/internet/model/srpt_bid_strategy_1.csv ) >> "$job/logs/policy_updates.log" 2>&1 \
        || { log "policy update FAILED (see $job/logs/policy_updates.log)"; return 1; }
    "$PY" - "$job/ewma_bid_cdf.txt" >> "$job/logs/avg_price.txt" <<'EOF'
import sys, numpy as np
d = np.loadtxt(sys.argv[1], delimiter=',')
F = np.insert(d[:, 1], 0, 0.0)
print('%.2f' % float(np.sum(np.diff(F) * d[:, 0])))
EOF
}

# update_slo_policies JOB TRACE_DIR [GAMMA]
#   Same price update, then scripts/gen_slo_targets.py: draws the per-flow SLO
#   population (scripts/slo_targets.csv) and inverts each SLO into the
#   smallest entitlement that meets it, writing one table per SLO id.
update_slo_policies() {
    local job=$1 tr=$2 gamma=${3:-0.5}
    ( cd "$job" && "$PY" scripts/plot_bid.py 0 1 --results "$tr" --gamma "$gamma" \
        && "$PY" scripts/gen_slo_targets.py "${SLO_NUM_FLOWS:-500}" ) >> "$job/logs/policy_updates.log" 2>&1 \
        || { log "SLO policy update FAILED (see $job/logs/policy_updates.log)"; return 1; }
}

# init_slo_policies JOB : draw the SLO population and fit one table per SLO id
#   from the job's current price CDF (needed before the first --slo_test=1 run,
#   which loads src/internet/model/<type>_bid_strategy_<id>.csv for every id).
init_slo_policies() {
    local job=$1
    ( cd "$job" && "$PY" scripts/gen_slo_targets.py "${SLO_NUM_FLOWS:-500}" ) >> "$job/logs/policy_updates.log" 2>&1 \
        || { log "SLO policy init FAILED (see $job/logs/policy_updates.log)"; return 1; }
}

# run_market_point JOB PREFIX SIM SEED WARMUPS GAMMA [sim args...]
#   The measurement protocol used for the static (per-load) figures:
#   WARMUPS market runs on shifted seeds, each followed by a policy update,
#   then the measured DMart (FIFO) run on SEED, one more policy update, and
#   the measured DMart (Prio) run on SEED with the same policies.
run_market_point() {
    local job=$1 prefix=$2 sim=$3 seed=$4 warm=$5 gamma=$6; shift 6
    local i
    for ((i = 1; i <= warm; i++)); do   # not seq: BSD seq counts down when warm is 0
        run_sim "$job" "${prefix}_dmart_fifo_warm$i" "$sim" dmart_fifo "$@" --seed=$((seed + 1000 + i)) || return 1
        update_policies "$job" "$job/traces/${prefix}_dmart_fifo_warm$i" "$gamma" || return 1
    done
    run_sim "$job" "${prefix}_dmart_fifo" "$sim" dmart_fifo "$@" --seed="$seed" || return 1
    update_policies "$job" "$job/traces/${prefix}_dmart_fifo" "$gamma" || return 1
    run_sim "$job" "${prefix}_dmart_prio" "$sim" dmart_prio "$@" --seed="$seed" || return 1
}

# ---- baselines that need a pre-pass ---------------------------------------
# pq_thresholds JOB TRACE_DIR : size thresholds for the 8-level priority
#   queue baseline, computed from the flow sizes of a pFabric run.
pq_thresholds() {
    local job=$1 tr=$2
    ( cd "$job" && "$PY" get_thresh.py "$tr/AITraces/flowsize_trace.txt" priority_thresholds.txt ) >> "$job/logs/policy_updates.log" 2>&1
}

# sincronia_order JOB TRACE_DIR KEY
#   Sincronia is emulated by replaying the coflow trace of a pFabric run in
#   Sincronia's flow-level simulator and using the resulting flow order as
#   pFabric priorities (test_type 6). The flow-level simulator needs Gurobi;
#   if it is not built, a precomputed ordering experiments/<fig>/sincronia_orders/KEY.csv
#   (set SINC_PRECOMP to that directory) is used instead. Returns 1 if neither works.
sincronia_order() {
    local job=$1 tr=$2 key=$3
    local sdir="$job/sincronia_onlinesim"
    [ -d "$sdir" ] || cp -R "$NS3_ROOT/sincronia/simulator/onlinesim" "$sdir"
    if [ ! -x "$sdir/onlinesim" ]; then
        (cd "$sdir" && make all > make.log 2>&1) || true
    fi
    if [ -x "$sdir/onlinesim" ]; then
        cp "$tr/AITraces/cflow_trace.txt" "$tr/AITraces/flowtype_trace.txt" "$sdir/"
        ( cd "$sdir" && ./onlinesim cflow_trace.txt output.txt 8 > output.log 2>&1 \
            && "$PY" extract_order.py output.txt > /dev/null \
            && "$PY" perf_meas.py output.txt flowtype_trace.txt > "$job/logs/${key}_sincronia_flowsim.log" 2>&1 ) || return 1
        mv -f "$sdir/cflow_order.csv" "$job/cflow_order.csv"
        mkdir -p "$job/sincronia_orders"; cp "$job/cflow_order.csv" "$job/sincronia_orders/$key.csv"
        return 0
    fi
    if [ -n "${SINC_PRECOMP:-}" ] && [ -f "$SINC_PRECOMP/$key.csv" ]; then
        cp "$SINC_PRECOMP/$key.csv" "$job/cflow_order.csv"
        log "sincronia: using precomputed ordering $key.csv (Gurobi not available)"
        return 0
    fi
    log "sincronia: flow-level simulator not built and no precomputed ordering for $key; skipping Sincronia"
    return 1
}

# ---- notes for the person running the script -------------------------------
# note_start "Figure 12" "what it measures" OUT "expected time": printed once
# before the simulations start.
note_start() {
    printf '\n==> %s: %s\n' "$1" "$2"
    printf '    results go to:       %s\n' "$3"
    printf '    expected time:       %s\n' "$4"
    printf '    follow the progress: tail -f %s/run.log\n\n' "$3"
}
# note_end "Figure 12" OUT fig12.pdf [more files]: printed when everything is
# done; says how many simulations ran and where the figure and tables are.
note_end() {
    local fig=$1 out=$2; shift 2
    local ok fail f
    ok=$(grep -c '\] done ' "$out/run.log" 2>/dev/null || true); ok=${ok:-0}
    fail=$(grep -c 'FAILED' "$out/run.log" 2>/dev/null || true); fail=${fail:-0}
    printf '\n==> %s finished: %s simulations completed, %s failed\n' "$fig" "$ok" "$fail"
    for f in "$@"; do
        [ -e "$out/$f" ] && printf '    figure:                 %s/%s\n' "$out" "$f"
    done
    printf '    per-run metrics:        %s/summary.csv\n' "$out"
    [ -s "$out/compare_to_paper.txt" ] && printf '    this run vs the paper:  %s/compare_to_paper.txt\n' "$out"
    [ "$fail" -gt 0 ] && printf '    some simulations FAILED; the reasons are in %s/run.log\n' "$out"
    printf '\n'
}

# ---- parallel helpers ------------------------------------------------------
# throttle : wait until fewer than DMART_JOBS background jobs are running
throttle() {
    while [ "$(jobs -rp | wc -l)" -ge "$DMART_JOBS" ]; do sleep 5; done
}

# summarize OUTDIR : merge all logs/*.json under OUTDIR into OUTDIR/summary.csv
summarize() {
    "$PY" "$LIB_DIR/summarize.py" "$1"
}
