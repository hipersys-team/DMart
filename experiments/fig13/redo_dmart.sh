#!/usr/bin/env bash
# Re-run the DMart (FIFO) chains of Fig 13 at the loads whose warm-up/policy
# updates were lost when the disk filled up. Baseline runs in the job dirs are kept.
#   load 0.7: warm-ups done; redo the policy update from warm-up 2, then the measured run
#   load 0.9: reset the price CDF and tables to the seed state and run the whole chain
source "$(dirname "$0")/../lib/common.sh"
HERE=$(cd "$(dirname "$0")" && pwd); OUT="$HERE/out"
NCF=500; SEED=4; WARM=2; GAMMA=0.5; SIM=testflow-ndp
WL="--sl=0 --dl=0 --cl=1.0 --fl=0 --sh=1.0 --num_flows=$NCF --slo_test=0 --num_bursts=1"
ensure_built $SIM || exit 1
echo "fig13 redo start $(date)" | tee -a "$OUT/run.log"
(
    job=$(mkjob "$OUT/load0.7"); p=l0.7
    update_policies "$job" "$job/traces/${p}_dmart_fifo_warm2" "$GAMMA" || exit 1
    run_sim "$job" "${p}_dmart_fifo" $SIM dmart_fifo $WL --load=0.7 --seed=$SEED
) >> "$OUT/run.log" 2>&1 &
(
    job=$(mkjob "$OUT/load0.9"); p=l0.9
    cp "$SEED_STATE/ewma_bid_cdf.txt" "$job/"
    for f in dl srpt fair; do cp "$SEED_STATE/policies/${f}_bid_strategy_0.csv" "$job/src/internet/model/"; done
    for i in $(seq 1 $WARM); do
        run_sim "$job" "${p}_dmart_fifo_warm$i" $SIM dmart_fifo $WL --load=0.9 --seed=$((SEED + 1000 + i)) || exit 1
        update_policies "$job" "$job/traces/${p}_dmart_fifo_warm$i" "$GAMMA" || exit 1
    done
    run_sim "$job" "${p}_dmart_fifo" $SIM dmart_fifo $WL --load=0.9 --seed=$SEED
) >> "$OUT/run.log" 2>&1 &
wait
summarize "$OUT"
"$PY" "$HERE/plot.py" "$OUT" || true
echo "fig13 redo done $(date)" | tee -a "$OUT/run.log"
