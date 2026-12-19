#!/usr/bin/env bash
# Collect the out/ directories of reference runs from several machines into
# reference_results/<fig>/ (logs + JSON + summary, no raw traces), merging
# Fig 10 / Fig 15 parts that were run on different hosts, then re-summarize
# and plot each figure.
#
# Usage: experiments/collect_reference_results.sh [DEST]   (edit HOSTS below for your machines;
# the entries show how our reference run was spread over four servers and a laptop)
# Each entry: "<ssh host>:<remote out dir>:<figure dir name>"
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ART=$(dirname "$HERE")
DEST=${1:-$ART/reference_results}
PY=${PYTHON:-python3}
"$PY" -c "import numpy" 2>/dev/null || PY=python3.11
HOSTS=(
  # "<ssh user>@<host>:<remote out dir>:<figure dir>"  or  "local:<out dir>:<figure dir>"
  "user@host1:~/DMart/experiments/fig12/out:fig12"
  "user@host1:~/DMart/experiments/fig14/out:fig14"          # heterogeneous mix
  "user@host2:~/DMart/experiments/fig14/out:fig14"          # homogeneous mix
  "user@host2:~/DMart/experiments/fig15/out:fig15"          # DMart part
  "local:$HERE/fig15/out_pfabsinc:fig15"                    # pFabric + Sincronia part
  "user@host3:~/DMart/experiments/fig11/out:fig11/seed26"
  "user@host3:~/DMart/experiments/fig11/out_seed27:fig11/seed27"
  "user@host3:~/DMart/experiments/fig11/out_seed28:fig11/seed28"
  "user@host4:~/DMart/experiments/fig10/out_baselines:fig10"  # DCTCP, Homa, NDP
  "local:$HERE/fig10/out_fifo:fig10"
  "local:$HERE/fig10/out_prio:fig10"
  "local:$HERE/fig10/out_pfabsinc:fig10"
  "user@host4:~/DMart/experiments/fig13/out:fig13"
  "local:$HERE/fig13/out_sincronia:fig13"
)
# keep: logs/ (txt+json), *.csv, avg_price, sincronia orders, run.log; drop traces/ and job copies of tables
FILTER=(--include '*/' --include 'logs/***' --include '*.csv' --include 'run.log' --include 'sincronia_orders/***' --include 'ewma_bid_cdf.txt' --exclude '*')
for e in "${HOSTS[@]}"; do
    host=${e%%:*}; rest=${e#*:}; src=${rest%%:*}; fig=${rest#*:}
    mkdir -p "$DEST/$fig"
    if [ "$host" = local ]; then
        rsync -a "${FILTER[@]}" "$src/" "$DEST/$fig/"
    else
        rsync -az "${FILTER[@]}" "$host:$src/" "$DEST/$fig/"
    fi && echo "collected $host:$src -> $DEST/$fig"
done
for fig in "$DEST"/fig*; do
    f=$(basename "$fig")
    # Fig 11 is kept as one directory per seed; its plot.py takes them all and shows the spread
    if ls -d "$fig"/seed* >/dev/null 2>&1; then
        for d in "$fig"/seed*; do "$PY" "$HERE/lib/summarize.py" "$d" || true; done
        "$PY" "$HERE/$f/plot.py" "$fig"/seed* > "$fig/compare_to_paper.txt" 2>&1 \
            && echo "plotted $f over $(ls -d "$fig"/seed* | wc -l | tr -d ' ') seeds (table in $fig/compare_to_paper.txt)" || echo "plot failed for $f"
        # the multi-seed plot lands in the first seed directory; keep a copy at the top level
        first=$(ls -d "$fig"/seed* | head -n 1); cp "$first"/fig*.pdf "$first"/fig*.png "$fig"/ 2>/dev/null
        continue
    fi
    "$PY" "$HERE/lib/summarize.py" "$fig" && "$PY" "$HERE/$f/plot.py" "$fig" > "$fig/compare_to_paper.txt" 2>&1 && echo "plotted $f (table in $fig/compare_to_paper.txt)" || echo "plot failed for $f"
done
du -sh "$DEST"
