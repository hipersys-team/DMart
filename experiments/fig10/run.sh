#!/usr/bin/env bash
# Figure 10 (and appendix Figure 20) - datacenter dynamics: 43 epochs of
# drifting load / size mix / objective mix with all four objectives
# (latency, deadline, coflow, 10% min-bandwidth) plus ~5% best effort.
#
# Each epoch is an independent simulation of ~1000 flow arrivals (plus coflow
# members and burst flows) with the parameters of one row of
# paper_run/workload_drift_trace_43epochs.csv:
#     seed,load,sh,dl,cl,fl,sl,burst,hotspot
# DMart's bidding policies are re-fitted after every epoch from the prices
# observed in that epoch (plot_bid.py EWMA gamma 0.75 -> bid_dp.py), exactly
# as in paper_run/run_drift_asrun.sh. Baseline epochs are independent and run
# in parallel; the two DMart passes are sequential chains.
#
#   !!! COST WARNING !!!
#   7 schemes x 43 epochs = 301 simulations of 7-15 min each. The DMart
#   passes are sequential (~6-8 h each); baselines parallelize across cores.
#   Budget ~1 day on a 32-core machine, several days on a laptop. Use --quick
#   (8 epochs) for a trend check, or --schemes to run one scheme per machine.
#
# Usage:
#   run.sh [--quick] [--epochs "1 2 3"] [--schemes "dmart_fifo dmart_prio homa ndp dctcp pfabric sincronia"]
#          [--out DIR] [--trace CSV] [--flows N] [--gamma G] [--jobs N]
# Sincronia needs the flow-level simulator (Gurobi) or precomputed orderings in
# sincronia_orders/<epoch>.csv (set SINC_PRECOMP); otherwise it is skipped.

source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd)

OUT="$HERE/out"
TRACE="$HERE/paper_run/workload_drift_trace_43epochs.csv"
SCHEMES="dmart_fifo dmart_prio homa ndp dctcp pfabric sincronia"
EPOCHS=""; FLOWS=1000; GAMMA=0.75
export SINC_PRECOMP=${SINC_PRECOMP:-$HERE/sincronia_orders}
while [ $# -gt 0 ]; do
    case "$1" in
        --quick) EPOCHS="1 2 3 4 5 6 7 8" ;;
        --epochs) EPOCHS=$2; shift ;;
        --schemes) SCHEMES=$2; shift ;;
        --out) OUT=$2; shift ;;
        --trace) TRACE=$2; shift ;;
        --flows) FLOWS=$2; shift ;;
        --gamma) GAMMA=$2; shift ;;
        --jobs) DMART_JOBS=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
SIM=testflow-ndp
ensure_built $SIM || exit 1
mkdir -p "$OUT"
echo "fig10 start $(date) schemes=[$SCHEMES] epochs=[${EPOCHS:-all}] flows=$FLOWS gamma=$GAMMA" | tee -a "$OUT/run.log"
note_start "Figure 10 (and appendix Figure 20)" "43 epochs of datacenter dynamics with deadline, coflow, latency and minimum-bandwidth traffic; 7 schemes, about 300 simulations" "$OUT" "about one day on 12 cores for the full run (DMart chains are sequential); 2 h with --quick"

# epoch k -> simulator arguments (from the trace row)
epoch_args() {
    local k=$1
    awk -F, -v k="$k" 'NR==k {printf "--seed=%s --load=%s --sh=%s --dl=%s --cl=%s --fl=%s --sl=%s --burst=%s --hotspot=%s", $1,$2,$3,$4,$5,$6,$7,$8,$9}' "$TRACE"
}
NEPOCH=$(grep -c . "$TRACE")
[ -z "$EPOCHS" ] && EPOCHS=$(seq 1 "$NEPOCH")
# --conc_cflows=0: every flow of a coflow picks its own random hosts, as in the
# tree that produced the paper's Fig 10 / Fig 20.
# With the simulator default (shared hosts) DMart (Prio) CCT is about 2x DCTCP,
# because TCP's doubling retransmit timeout stalls a few flows of each coflow;
# --rto_backoff=0 (fixed 200us timeout, not used by the paper) removes that.
COMMON="--num_flows=$FLOWS --num_bursts=1 --slo_test=0 --conc_cflows=0"
ename() { printf 'e%02d_%s' "$1" "$2"; }

# DMart chain: one job dir per variant, policies carried from epoch to epoch
run_dmart_chain() {
    local variant=$1 k job
    job=$(mkjob "$OUT/$variant")
    for k in $EPOCHS; do
        run_sim "$job" "$(ename "$k" "$variant")" $SIM "$variant" $COMMON $(epoch_args "$k") || return 1
        update_policies "$job" "$job/traces/$(ename "$k" "$variant")" "$GAMMA" || return 1
    done
}

# independent baselines: one job dir per scheme, epochs in parallel
run_baseline() {
    local s=$1 k job
    job=$(mkjob "$OUT/$s")
    for k in $EPOCHS; do
        throttle
        run_sim "$job" "$(ename "$k" "$s")" $SIM "$s" $COMMON $(epoch_args "$k") &
    done
    wait
}

# pFabric + Sincronia: Sincronia replays the pFabric epoch's coflow trace
run_pfabric_sincronia() {
    local with_sinc=$1 k job
    job=$(mkjob "$OUT/pfabric")
    for k in $EPOCHS; do
        throttle
        (
            run_sim "$job" "$(ename "$k" pfabric)" $SIM pfabric $COMMON $(epoch_args "$k") || exit 1
            if [ "$with_sinc" = 1 ]; then
                # each epoch needs its own cwd because cflow_order.csv is read from there
                local sj; sj=$(mkjob "$OUT/sincronia/e$k")
                if sincronia_order "$sj" "$job/traces/$(ename "$k" pfabric)" "e$k"; then
                    run_sim "$sj" "$(ename "$k" sincronia)" $SIM sincronia $COMMON $(epoch_args "$k")
                fi
            fi
        ) &
    done
    wait
}

for s in $SCHEMES; do
    case "$s" in
        dmart_fifo|dmart_prio) run_dmart_chain "$s" >> "$OUT/run.log" 2>&1 & ;;
        pfabric)   case " $SCHEMES " in *" sincronia "*) WS=1 ;; *) WS=0 ;; esac
                   run_pfabric_sincronia $WS >> "$OUT/run.log" 2>&1 & ;;
        sincronia) case " $SCHEMES " in *" pfabric "*) ;; *) run_pfabric_sincronia 1 >> "$OUT/run.log" 2>&1 & ;; esac ;;
        homa|ndp|dctcp|reno|d2tcp|xpass) run_baseline "$s" >> "$OUT/run.log" 2>&1 & ;;
        *) echo "unknown scheme $s" ;;
    esac
    sleep 1
done
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$HERE/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig10 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 10 (and appendix Figure 20)" "$OUT" fig10_cdfs.pdf fig20_series.pdf
