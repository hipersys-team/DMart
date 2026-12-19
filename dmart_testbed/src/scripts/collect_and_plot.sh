#!/usr/bin/env bash
# collect_and_plot.sh - pull the runs of a sweep from both senders and draw the figure.
#
#   ./collect_and_plot.sh srpt      # Fig 16, after sweep.sh on both senders
#   ./collect_and_plot.sh srpt_dl   # Fig 17, after sweep_dl.sh on both senders
#
# Run from any machine that can ssh to both senders without a password (a laptop
# or one of the senders). The figure opens in a window (SHOW=0 to only save) and
# lands in output/pdf/.
# Hosts come from testbed_hosts.py (or testbed_hosts_local.py). Environment overrides:
# TESTBED_SENDERS="host1 host2", TESTBED_USER=<ssh user>, TESTBED_DOMAIN=<dns suffix>,
# TESTBED_REMOTE_DIR=<this directory on the senders, relative to their $HOME>, PYTHON=<interpreter with numpy>.
set -euo pipefail
cd "$(dirname "$0")"
WHAT=${1:?srpt or srpt_dl}; LOADS=${2:-"30 50 70"}; MODES=${3:-"dmart reno cubic dctcp"}; FLOWS=${FLOWS:-1000}; PY=${PYTHON:-python3}
for mode in $MODES; do
  for pct in $LOADS; do
    if [ "$WHAT" = srpt ]; then
      name="${mode}_dumbbell_2_servers_$((2*FLOWS))_flows_websearch_scale10_load${pct}_seed1"; dest="results/srpt_only/$name"
    else
      name="srpt_dl-${FLOWS}-load${pct}-slack1-10ms-${mode}"; dest="results/$name"
    fi
    echo "== collecting $name"
    "$PY" srpt_experiment.py collect --remote-run "runs/$name" --out "$dest"
  done
done
# SHOW=1 (default) opens the figure in a window and saves it; SHOW=0 only saves.
if [ "${SHOW:-1}" = 1 ]; then
  if [ "$WHAT" = srpt ]; then "$PY" plot_srpt_comparison.py --show; else "$PY" plot_srpt_dl_comparison.py; fi
else
  if [ "$WHAT" = srpt ]; then MPLBACKEND=Agg "$PY" plot_srpt_comparison.py; else MPLBACKEND=Agg "$PY" plot_srpt_dl_comparison.py --save-only; fi
fi
echo "figures: $(ls output/pdf/*.pdf | tr '\n' ' ')"
