#!/usr/bin/env bash
# sweep.sh - Fig 16 (latency-sensitive flows only) on THIS sender.
#
#   sudo DMART_HOST=host1 ./sweep.sh START_EPOCH ["0.3 0.5 0.7"] ["dmart reno cubic dctcp"]
#
# Run the same command, with the same START_EPOCH, on the other sender (DMART_HOST=host2);
# both then start every run at the same moment. Pick START_EPOCH once:
#   python3 -c 'import time; print(int(time.time())+20)'
#
# DMart warms up like the simulations do: at each load it first runs WARMUPS (default 2)
# rounds on other seeds, and after each round refits its bidding tables from the prices
# the switch reported (refit_local.py). The measured run then uses the refitted tables.
# The first round starts from TABLES (default auto = bid_tables/learned_load<pct>_*).
# Baselines run once per load. GAP (30 s) separates runs, REFIT_GAP (60 s) follows a
# warm-up round so the refit has time to finish.
#
# Needs: receivers listening (../host/flow_gen --server 5201), bid_loader running on
# every host for the dmart runs, binaries built (make -C ../host).
# Afterwards, from any machine that can ssh to both senders:  ./collect_and_plot.sh srpt
set -euo pipefail
cd "$(dirname "$0")"
# Under sudo, Python runs as root and misses packages installed with pip --user
# (numpy, pandas for the refit); add the invoking user's package folder.
if [ -n "${SUDO_USER:-}" ]; then
  usersite=$(sudo -u "$SUDO_USER" python3 -c 'import site; print(site.getusersitepackages())' 2>/dev/null || true)
  [ -n "$usersite" ] && export PYTHONPATH="$usersite${PYTHONPATH:+:$PYTHONPATH}"
fi
START=${1:?START_EPOCH}; LOADS=${2:-"0.3 0.5 0.7"}; MODES=${3:-"dmart reno cubic dctcp"}
FLOWS=${FLOWS:-1000}; GAP=${GAP:-30}; REFIT_GAP=${REFIT_GAP:-60}; WARMUPS=${WARMUPS:-2}
TABLES=${TABLES:-auto}
table_dir() { if [ "$TABLES" = auto ]; then ls -d bid_tables/learned_load$1_* 2>/dev/null | head -n 1; else echo "$TABLES"; fi; }
at=$START; k=0
run() {   # run NAME SEED MODE LOAD TABLE_DIR
  local extra=(); [ "$3" = dmart ] && extra=(--srpt-table "$5/srpt_bid_strategy_0.csv")
  echo "== run $k: $1 (starts at $at)"
  ./poisson_test.sh "$FLOWS" "$at" --load "$4" --mode "$3" --scale 10 --seed "$2" --threads 8 "${extra[@]}" --out "runs/$1"
  k=$((k+1))
}
for mode in $MODES; do
  for load in $LOADS; do
    pct=$(python3 -c "print(int(round($load*100)))")
    name="${mode}_dumbbell_2_servers_$((2*FLOWS))_flows_websearch_scale10_load${pct}_seed1"
    tables=$(table_dir $pct)
    if [ "$mode" = dmart ]; then
      for ((i=1; i<=WARMUPS; i++)); do
        run "${name}_warm$i" $((100+i)) "$mode" "$load" "$tables"
        python3 refit_local.py "runs/${name}_warm$i" "runs/${name}_warm${i}_tables"
        tables="runs/${name}_warm${i}_tables"; at=$((at + REFIT_GAP))
      done
    fi
    run "$name" 1 "$mode" "$load" "$tables"; at=$((at + GAP))
  done
done
echo "Fig 16 sweep done on $(hostname -s). When the other sender is done too:  ./collect_and_plot.sh srpt"
