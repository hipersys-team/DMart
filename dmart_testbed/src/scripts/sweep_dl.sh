#!/usr/bin/env bash
# sweep_dl.sh - Fig 17 (half latency-sensitive, half deadline flows) on THIS sender.
#
#   sudo DMART_HOST=host1 ./sweep_dl.sh START_EPOCH ["0.3 0.5 0.7"] ["dmart reno cubic dctcp"]
#
# Same protocol as sweep.sh, including the DMart warm-up rounds and refits. Each sender
# offers 1000 flows, 500 with the latency objective and 500 with a deadline whose slack
# is uniform in 1 to 10 ms (the paper's setting).
# Afterwards, from any machine that can ssh to both senders:  ./collect_and_plot.sh srpt_dl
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
  echo "== run $k: $1 (starts at $at)"
  python3 srpt_dl_test.py poisson "$at" --flows "$FLOWS" --load "$4" --mode "$3" --scale 10 --seed "$2" \
      --deadline-fraction 0.5 --slack-min-us 1000 --slack-max-us 10000 --table-dir "$5" --out "runs/$1"
  k=$((k+1))
}
for mode in $MODES; do
  for load in $LOADS; do
    pct=$(python3 -c "print(int(round($load*100)))")
    name="srpt_dl-${FLOWS}-load${pct}-slack1-10ms-${mode}"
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
echo "Fig 17 sweep done on $(hostname -s). When the other sender is done too:  ./collect_and_plot.sh srpt_dl"
