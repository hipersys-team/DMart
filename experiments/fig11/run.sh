#!/usr/bin/env bash
# Figure 11 - meeting explicit SLOs. At 90% load ~15% of flows carry an
# explicit latency (slowdown), deadline or minimum-bandwidth SLO; DMart's
# bidding agents invert each SLO into an entitlement using the observed
# global price distribution (scripts/gen_slo_targets.py -> bid_dp.py --mode
# slo). The remaining ~85% form one of two background markets:
#   web  : latency-sensitive short web-RPC flows (WebSearch, SRPT bidding)
#   best : half short web-RPC flows, half low-tier best-effort storage flows
#          (Uniform sizes, constant minimum bid). With only best-effort flows
#          in the background every scheme misses 2-5x more SLOs than in the
#          paper's panel and the market prices collapse to the minimum bid;
#          the 50/50 mix reproduces the paper's bars.
# Metric: % of SLO flows that missed their SLO, per scheme.
# Schemes: DMart (FIFO), DMart (Prio), pFabric, Homa, NDP, DCTCP, D2TCP, Reno.
#
# Usage: run.sh [--quick] [--out DIR] [--bg "web best"] [--flows N] [--slo-flows M]
#               [--warmups W] [--seed S] [--schemes "pfabric homa ndp dctcp d2tcp reno"] [--load L]
#               [--sim-args "extra simulator options"]
# Defaults = paper: load 0.9, 1000 flows of which 15% carry an SLO
# (850 background flows + 150 SLO flows; scripts/slo_targets.csv is regenerated
# per warm-up from the price CDF), 3 warm-ups. --quick: 340 + 60 flows, 1 warm-up.
# Cost: ~8 runs per background x ~10 min; ~40 min per background on 8 cores.

source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT="$HERE/out"; BGS="web best"; FLOWS=850; SLO_FLOWS=150; WARM=3; SEED=26; LOAD=0.9; GAMMA=0.5
BASELINES="pfabric homa ndp dctcp d2tcp reno"
while [ $# -gt 0 ]; do
    case "$1" in
        --quick) FLOWS=340; SLO_FLOWS=60; WARM=1 ;;
        --out) OUT=$2; shift ;;
        --bg) BGS=$2; shift ;;
        --flows) FLOWS=$2; shift ;;
        --slo-flows) SLO_FLOWS=$2; shift ;;
        --warmups) WARM=$2; shift ;;
        --seed) SEED=$2; shift ;;
        --load) LOAD=$2; shift ;;
        --sim-args) SIMARGS=$2; shift ;;        # extra simulator options, e.g. "--rto_backoff=0"
        --schemes) BASELINES=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
export SLO_NUM_FLOWS=$SLO_FLOWS
SIM=testflow-ndp
ensure_built $SIM || exit 1
mkdir -p "$OUT"; echo "fig11 start $(date) bg=[$BGS] flows=$FLOWS slo_flows=$SLO_FLOWS warmups=$WARM load=$LOAD" | tee -a "$OUT/run.log"
note_start "Figure 11" "flows with explicit latency, deadline and bandwidth SLOs over a web-RPC or a best-effort background; SLO miss rate per scheme" "$OUT" "about 1.5 h on a 32-core server per seed; 25 min with --quick"

bg_args() {
    case "$1" in
        web)  echo "--sl=1.0 --dl=0 --cl=0 --fl=0 --sh=1.0" ;;        # all background = SRPT web flows
        best) echo "--sl=0.5 --dl=0 --cl=0 --fl=0 --sh=1.0" ;;        # half short web flows, half best-effort storage flows (Uniform sizes, constant minimum bid)
        *) echo "bad background $1" >&2; return 1 ;;
    esac
}

run_bg() {
    local bg=$1
    local job; job=$(mkjob "$OUT/$bg")
    local wl; wl="$(bg_args "$bg") --num_flows=$FLOWS --num_bursts=1 --slo_test=1 --load=$LOAD ${SIMARGS:-}"
    local p="$bg"
    # Warm-ups: market run on a shifted seed, then re-draw the SLO population and
    # re-invert every SLO against the updated price CDF (writes per-SLO tables).
    # SLO population + per-SLO tables from the seed price CDF (the simulator needs them at start)
    init_slo_policies "$job" || return 1
    local i
    for ((i = 1; i <= WARM; i++)); do   # not seq: BSD seq counts down when WARM is 0
        run_sim "$job" "${p}_dmart_fifo_warm$i" $SIM dmart_fifo $wl --seed=$((SEED + 1000 + i)) || return 1
        update_slo_policies "$job" "$job/traces/${p}_dmart_fifo_warm$i" "$GAMMA" || return 1
    done
    # Measured runs: all schemes see the same SLO population (scripts/slo_targets.csv)
    local s
    for s in $BASELINES; do
        throttle
        run_sim "$job" "${p}_$s" $SIM "$s" $wl --seed="$SEED" &
    done
    run_sim "$job" "${p}_dmart_fifo" $SIM dmart_fifo $wl --seed="$SEED"
    run_sim "$job" "${p}_dmart_prio" $SIM dmart_prio $wl --seed="$SEED"
    wait
}

for bg in $BGS; do
    run_bg "$bg" >> "$OUT/run.log" 2>&1 &
    sleep 2
done
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$HERE/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig11 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 11" "$OUT" fig11.pdf
