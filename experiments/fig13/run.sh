#!/usr/bin/env bash
# Figure 13 - single-objective benchmark, coflows (Shortest Effective
# Bottleneck First bidding). All traffic is coflows: each coflow has a random
# number of concurrent flows with Uniform sizes between random host pairs
# (the simulator's --cl=1.0 workload). Metric: average coflow completion time.
# Schemes: DMart (FIFO), pFabric, DCTCP, Sincronia (flow order from
# Sincronia's flow-level simulator replayed as pFabric priorities).
#
# Usage: run.sh [--quick] [--out DIR] [--loads "0.5 0.7 0.9"] [--coflows N]
#               [--seed S] [--schemes "pfabric dctcp"] [--warmups W]
# Defaults = paper: loads 0.5 0.7 0.9, 500 coflow arrivals, 2 warm-ups.
# --quick: load 0.7, 80 coflows, 1 warm-up.
# Sincronia requires the Gurobi-linked flow-level simulator
# (ns-3-dev/sincronia/simulator/onlinesim) or a precomputed ordering in
# sincronia_orders/l<load>.csv; otherwise it is skipped with a warning.
# (market-simulator-fattree-coflow-trace.cc replays the Facebook coflow trace
# instead; it is kept in the tree but not used for this figure.)

source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT="$HERE/out"; LOADS="0.5 0.7 0.9"; NCF=500; SEED=4; WARM=2; GAMMA=0.5
BASELINES="pfabric dctcp"
export SINC_PRECOMP=${SINC_PRECOMP:-$HERE/sincronia_orders}
while [ $# -gt 0 ]; do
    case "$1" in
        --quick) LOADS="0.7"; NCF=80; WARM=1 ;;
        --out) OUT=$2; shift ;;
        --loads) LOADS=$2; shift ;;
        --coflows) NCF=$2; shift ;;
        --seed) SEED=$2; shift ;;
        --warmups) WARM=$2; shift ;;
        --schemes) BASELINES=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
SIM=testflow-ndp
ensure_built $SIM || exit 1
mkdir -p "$OUT"; echo "fig13 start $(date) loads=[$LOADS] coflows=$NCF warmups=$WARM" | tee -a "$OUT/run.log"
note_start "Figure 13" "single objective, coflows (SEBF bidding): average coflow completion time vs load" "$OUT" "12 to 15 h on a 32-core server (the DMart warm-ups run one after another); 1 to 1.5 h with --quick"
WL="--sl=0 --dl=0 --cl=1.0 --fl=0 --sh=1.0 --num_flows=$NCF --slo_test=0 --num_bursts=1"

run_load() {
    local load=$1
    local job; job=$(mkjob "$OUT/load$load")
    local p="l$load"
    # pFabric first: its coflow trace feeds Sincronia's flow-level simulator
    run_sim "$job" "${p}_pfabric" $SIM pfabric $WL --load="$load" --seed="$SEED" || return 1
    if sincronia_order "$job" "$job/traces/${p}_pfabric" "$p"; then
        run_sim "$job" "${p}_sincronia" $SIM sincronia $WL --load="$load" --seed="$SEED" &
    fi
    local s
    for s in $BASELINES; do
        [ "$s" = pfabric ] && continue
        throttle; run_sim "$job" "${p}_$s" $SIM "$s" $WL --load="$load" --seed="$SEED" &
    done
    # DMart (FIFO) with SEBF coflow bidding; warm-ups re-fit the SRPT table it uses
    local i
    for ((i = 1; i <= WARM; i++)); do   # not seq: BSD seq counts down when WARM is 0
        run_sim "$job" "${p}_dmart_fifo_warm$i" $SIM dmart_fifo $WL --load="$load" --seed=$((SEED + 1000 + i)) || return 1
        update_policies "$job" "$job/traces/${p}_dmart_fifo_warm$i" "$GAMMA" || return 1
    done
    run_sim "$job" "${p}_dmart_fifo" $SIM dmart_fifo $WL --load="$load" --seed="$SEED"
    wait
}

for load in $LOADS; do run_load "$load" >> "$OUT/run.log" 2>&1 & sleep 2; done
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$HERE/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig13 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 13" "$OUT" fig13.pdf
