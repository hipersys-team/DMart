#!/usr/bin/env bash
# Figure 12 - single-objective benchmark, latency-sensitive (SRPT-like) flows.
#
# All flows are WebSearch short flows with the latency bidding policy; we sweep
# offered load and compare average FCT of DMart (FIFO), DMart (Prio),
# TCP-NewReno, DCTCP, pFabric, Homa and NDP on the 144-host leaf-spine.
#
# Usage:
#   experiments/fig12.sh [--quick] [--out DIR] [--loads "0.4 0.5 ..."]
#                                        [--flows N] [--bursts B] [--warmups W] [--seed S]
#                                        [--schemes "reno dctcp pfabric homa ndp"]
#
# Defaults reproduce the paper setting: loads 0.4-0.9, 5 bursts of 1000
# WebSearch flows each (5000 flows per run; --num_flows=1000 --num_bursts=5),
# 3 market warm-up iterations before the measured DMart run.
# --quick: loads 0.5 0.9, 600 flows, 1 warm-up (~15 min on 8 cores).
#
# Cost: each 5000-flow run takes ~30-40 min of one core; one load point is
# 5 baselines in parallel + 5 sequential market runs (~3 h). Loads run in
# parallel, so the full figure needs ~3-4 h on a machine with >= 6 x 6 cores,
# or about a day on a laptop. Outputs: DIR/summary.csv and DIR/fig12.pdf.

source "$(dirname "$0")/../lib/common.sh"

OUT="$ART_ROOT/experiments/fig12/out"
LOADS="0.4 0.5 0.6 0.7 0.8 0.9"
FLOWS=1000; BURSTS=5; WARM=3; SEED=4; GAMMA=0.5
BASELINES="reno dctcp pfabric homa ndp"
while [ $# -gt 0 ]; do
    case "$1" in
        --quick) LOADS="0.5 0.9"; FLOWS=600; BURSTS=1; WARM=1 ;;
        --out) OUT=$2; shift ;;
        --loads) LOADS=$2; shift ;;
        --flows) FLOWS=$2; shift ;;
        --bursts) BURSTS=$2; shift ;;
        --warmups) WARM=$2; shift ;;
        --seed) SEED=$2; shift ;;
        --schemes) BASELINES=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
SIM=testflow-ndp
ensure_built $SIM || exit 1
mkdir -p "$OUT"; echo "fig12 start $(date)  loads=[$LOADS] flows=$FLOWS bursts=$BURSTS warmups=$WARM" | tee -a "$OUT/run.log"
note_start "Figure 12" "single objective, latency-sensitive WebSearch flows: average FCT vs load for 7 schemes" "$OUT" "5 h on a 32-core server, about a day on a laptop; 25 min with --quick"

# Workload: 100% latency-sensitive WebSearch flows (sl=1, sh=1 = all short),
# generated as BURSTS bursts of FLOWS flows each.
WL="--sl=1.0 --dl=0 --cl=0 --fl=0 --sh=1.0 --num_flows=$FLOWS --num_bursts=$BURSTS --slo_test=0"

run_load() {
    local load=$1
    local job; job=$(mkjob "$OUT/load$load")
    local p="l$load"
    # baselines are independent: run them concurrently
    local s
    for s in $BASELINES; do
        throttle
        run_sim "$job" "${p}_$s" $SIM "$s" $WL --load="$load" --seed="$SEED" &
    done
    # DMart: warm-ups -> measured FIFO -> measured Prio (sequential: shared policy tables)
    run_market_point "$job" "$p" $SIM "$SEED" "$WARM" "$GAMMA" $WL --load="$load"
    wait
}

for load in $LOADS; do
    run_load "$load" >> "$OUT/run.log" 2>&1 &
    sleep 2
done
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$(dirname "$0")/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig12 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 12" "$OUT" fig12.pdf
