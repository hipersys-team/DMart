#!/usr/bin/env bash
# Figure 14 - latency-sensitive + deadline-sensitive traffic under increasing load.
#
#   (a) heterogeneous mix : 90% latency flows with WebSearch sizes
#       (CDF/websearch_cdf.txt) + 10% deadline flows with LongFlow sizes
#       (CDF/deadline_cdf.txt, 3-5 MB); simulator testflow-ndp, --sl=0.9 --dl=0.1
#   (b) homogeneous mix   : every flow draws its size from WebSearch, DataMining
#       or Uniform (CDF/websearch_cdf.txt, datamining_cdf.txt, uniform_cdf.txt,
#       one third each); half the flows are deadline-sensitive, half
#       latency-sensitive (simulator homogennous_deadline_srpt_mix, mix hard-coded)
#
# Schemes: DMart (FIFO), DMart (Prio), TCP-NewReno, DCTCP, pFabric, Homa, NDP.
# Metrics: deadline miss rate (%) and normalized average FCT of latency flows.
#
# Usage:
#   run.sh [--mix hetero|homo|both] [--quick] [--out DIR] [--loads "0.5 ... 0.9"]
#          [--flows N] [--warmups W] [--seed S] [--schemes "..."]
# Defaults = paper: loads 0.5-0.9, 7000 flows per run (the simulator reports
# all noted flows), 3 market warm-ups. --quick: loads 0.5 0.9, 700 flows, 1 warm-up.
# Cost: ~45 min per 7000-flow run on one core; a load point is ~4 h (market
# runs are sequential); loads run in parallel -> ~4-5 h per mix on >= 30 cores.

source "$(dirname "$0")/../lib/common.sh"

MIX=both
OUT="$ART_ROOT/experiments/fig14/out"
LOADS="0.5 0.6 0.7 0.8 0.9"
FLOWS=7000; WARM=3; SEED=26; GAMMA=0.5
BASELINES="reno dctcp pfabric homa ndp"
while [ $# -gt 0 ]; do
    case "$1" in
        --mix) MIX=$2; shift ;;
        --quick) LOADS="0.5 0.9"; FLOWS=700; WARM=1 ;;
        --out) OUT=$2; shift ;;
        --loads) LOADS=$2; shift ;;
        --flows) FLOWS=$2; shift ;;
        --warmups) WARM=$2; shift ;;
        --seed) SEED=$2; shift ;;
        --schemes) BASELINES=$2; shift ;;
        --no-plot) NOPLOT=1 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
mkdir -p "$OUT"
echo "fig14 start $(date) mix=$MIX loads=[$LOADS] flows=$FLOWS warmups=$WARM" | tee -a "$OUT/run.log"
note_start "Figure 14" "latency + deadline traffic mixes under increasing load: deadline miss rate and normalized FCT" "$OUT" "9 h per mix on a 32-core server; 30 min with --quick"

run_mix() {
    local mix=$1 sim wl
    if [ "$mix" = hetero ]; then
        sim=testflow-ndp
        wl="--sl=0.9 --dl=0.1 --cl=0 --fl=0 --sh=1.0 --num_flows=$FLOWS --slo_test=0 --num_bursts=1"
    else
        sim=homogennous_deadline_srpt_mix
        # the mix is hard-coded in this simulator; the fraction flags are ignored
        wl="--num_flows=$FLOWS --slo_test=0 --num_bursts=1"
    fi
    ensure_built $sim || return 1
    local load
    for load in $LOADS; do
        (
            local job; job=$(mkjob "$OUT/$mix/load$load")
            local p="l$load" s
            for s in $BASELINES; do
                throttle
                run_sim "$job" "${p}_$s" $sim "$s" $wl --load="$load" --seed="$SEED" &
            done
            run_market_point "$job" "$p" $sim "$SEED" "$WARM" "$GAMMA" $wl --load="$load"
            wait
        ) >> "$OUT/run.log" 2>&1 &
        sleep 2
    done
}

case "$MIX" in
    hetero) run_mix hetero ;;
    homo)   run_mix homo ;;
    both)   run_mix hetero; run_mix homo ;;
    *) echo "bad --mix"; exit 1 ;;
esac
wait
summarize "$OUT"
[ -n "${NOPLOT:-}" ] || "$PY" "$(dirname "$0")/plot.py" "$OUT" 2>&1 | grep -v "^wrote" | tee "$OUT/compare_to_paper.txt" || true
echo "fig14 done $(date)" | tee -a "$OUT/run.log"
note_end "Figure 14" "$OUT" fig14.pdf
