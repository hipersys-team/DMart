#!/usr/bin/env bash
# Figure 15 - latency + deadline + coflow traffic under 40 epochs of workload
# drift (load, short-flow fraction, deadline and coflow fractions, bursts,
# hotspots). Schemes: DMart (FIFO), pFabric, Sincronia (flow order from the
# flow-level simulator replayed as pFabric priorities).
# Metrics per epoch: deadline miss rate, average normalized CCT of coflows,
# average normalized FCT of short flows, and DMart's average market price.
#
# Simulator: market-simulator-fattree-workloaddrift.cc. Epoch parameters come
# from paper_run/workload_drift_trace_fig15.csv (seed,load,sh,dl,cl,burst,hp),
# extracted from the record paper_run/drift_record_random.txt that the paper
# figure was plotted from. sl = 1 - dl - cl.
# DMart's policies are re-fitted after every epoch (EWMA gamma 0.5 -> bid_dp).
# Note: the paper run used the older RL_*.py fitters; bid_dp.py is their
# current replacement (same DP, see docs/BIDDING_POLICIES.md).
#
# Cost: 40 epochs x (pFabric + Sincronia + DMart) at ~10-20 min each; the DMart
# chain is sequential (~8 h), pFabric/Sincronia epochs run in parallel.
# Usage: run.sh [--quick] [--epochs "1 2 3"] [--schemes "dmart_fifo pfabric sincronia"]
#               [--out DIR] [--trace CSV] [--jobs N] [--flows N]

source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT="$HERE/out"; TRACE="$HERE/paper_run/workload_drift_trace_fig15.csv"
SCHEMES="dmart_fifo pfabric sincronia"; EPOCHS=""; GAMMA=0.5
NFLOWS=500   # non-coflow arrivals per epoch; the paper record has ~500 (the simulator's default is 700)
export SINC_PRECOMP=${SINC_PRECOMP:-$HERE/sincronia_orders}
while [ $# -gt 0 ]; do
    case "$1" in
        --quick) EPOCHS="1 2 3 4 5 6" ;;
        --epochs) EPOCHS=$2; shift ;;
        --schemes) SCHEMES=$2; shift ;;
        --out) OUT=$2; shift ;;
        --trace) TRACE=$2; shift ;;
        --gamma) GAMMA=$2; shift ;;
        --jobs) DMART_JOBS=$2; shift ;;
        --flows) NFLOWS=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
SIM=workloaddrift
ensure_built $SIM || exit 1
mkdir -p "$OUT"; echo "fig15 start $(date) schemes=[$SCHEMES] epochs=[${EPOCHS:-all}]" | tee -a "$OUT/run.log"
note_start "Figure 15" "40 epochs of workload drift with latency, deadline and coflow traffic: DMart (FIFO), pFabric, Sincronia" "$OUT" "6 h on a 32-core server; 1.5 h with --quick"

epoch_args() {
    awk -F, -v k="$1" -v n="$NFLOWS" 'NR==k {sl=1-$4-$5; printf "--num_flows=%s --seed=%s --load=%s --sh=%s --dl=%s --cl=%s --sl=%.3f --burst=%s --hotspot=%s", n,$1,$2,$3,$4,$5,sl,$6,$7}' "$TRACE"
}
[ -z "$EPOCHS" ] && EPOCHS=$(seq 1 "$(grep -c . "$TRACE")")
ename() { printf 'e%02d_%s' "$1" "$2"; }

run_dmart_chain() {
    local job k; job=$(mkjob "$OUT/dmart_fifo")
    for k in $EPOCHS; do
        run_sim "$job" "$(ename "$k" dmart_fifo)" $SIM dmart_fifo $(epoch_args "$k") || return 1
        update_policies "$job" "$job/traces/$(ename "$k" dmart_fifo)" "$GAMMA" || return 1
    done
}
run_pfabric_sincronia() {
    local with_sinc=$1 k job; job=$(mkjob "$OUT/pfabric")
    for k in $EPOCHS; do
        throttle
        (
            run_sim "$job" "$(ename "$k" pfabric)" $SIM pfabric $(epoch_args "$k") --stop=4 || exit 1
            if [ "$with_sinc" = 1 ]; then
                local sj; sj=$(mkjob "$OUT/sincronia/e$k")
                if sincronia_order "$sj" "$job/traces/$(ename "$k" pfabric)" "e$k"; then
                    run_sim "$sj" "$(ename "$k" sincronia)" $SIM sincronia $(epoch_args "$k") --stop=4
                fi
            fi
        ) &
    done
    wait
}
for s in $SCHEMES; do
    case "$s" in
        dmart_fifo) run_dmart_chain >> "$OUT/run.log" 2>&1 & ;;
        pfabric) case " $SCHEMES " in *" sincronia "*) WS=1 ;; *) WS=0 ;; esac; run_pfabric_sincronia $WS >> "$OUT/run.log" 2>&1 & ;;
        sincronia) case " $SCHEMES " in *" pfabric "*) ;; *) run_pfabric_sincronia 1 >> "$OUT/run.log" 2>&1 & ;; esac ;;
        dctcp|reno|d2tcp|pq) ( job=$(mkjob "$OUT/$s"); for k in $EPOCHS; do throttle; run_sim "$job" "$(ename "$k" "$s")" $SIM "$s" $(epoch_args "$k") --stop=4 & done; wait ) >> "$OUT/run.log" 2>&1 & ;;
        *) echo "unknown scheme $s" ;;
    esac
    sleep 1
done
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$HERE/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig15 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 15" "$OUT" fig15.pdf
