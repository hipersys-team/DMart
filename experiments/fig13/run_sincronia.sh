#!/usr/bin/env bash
# Fig 13, Sincronia only. Use this on a machine with Gurobi when the main run
# was made somewhere without it (the runner then skips Sincronia). It reads the
# pFabric coflow traces of a finished output directory, computes Sincronia's
# flow order with the Gurobi-linked flow-level simulator and replays it.
#
# Usage: run_sincronia.sh OUTDIR [--loads "0.5 0.7 0.9"] [--coflows N] [--seed S]
# OUTDIR must contain load<L>/traces/l<L>_pfabric/AITraces/ for every load.
# The coflow count and seed must match the main run (defaults = paper).
source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1; shift
LOADS="0.5 0.7 0.9"; NCF=500; SEED=4
while [ $# -gt 0 ]; do
    case "$1" in
        --loads) LOADS=$2; shift ;;
        --coflows) NCF=$2; shift ;;
        --seed) SEED=$2; shift ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac; shift
done
SIM=testflow-ndp
ensure_built $SIM || exit 1
echo "fig13 sincronia start $(date) loads=[$LOADS] coflows=$NCF" | tee -a "$OUT/run.log"
WL="--sl=0 --dl=0 --cl=1.0 --fl=0 --sh=1.0 --num_flows=$NCF --slo_test=0 --num_bursts=1"
for load in $LOADS; do
    (
        job=$(mkjob "$OUT/load$load"); p="l$load"
        [ -d "$job/traces/${p}_pfabric/AITraces" ] || { echo "no pFabric trace for load $load" >&2; exit 1; }
        if sincronia_order "$job" "$job/traces/${p}_pfabric" "$p"; then
            run_sim "$job" "${p}_sincronia" $SIM sincronia $WL --load="$load" --seed="$SEED"
        fi
    ) >> "$OUT/run.log" 2>&1 &
done
wait
summarize "$OUT"
echo "fig13 sincronia done $(date)" | tee -a "$OUT/run.log"
