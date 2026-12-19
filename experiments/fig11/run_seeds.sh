#!/usr/bin/env bash
# Figure 11 reference protocol. Pass a fresh output directory to repeat it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if (( $# > 1 )) || [[ ${1:-} == -* ]]; then
    echo "Usage: $0 [output-directory]" >&2
    exit 2
fi
out=${1:-"$here/out_seeds"}
mkdir -p "$(dirname "$out")"
mkdir "$out" || { echo "Choose a fresh output directory for the three seeds." >&2; exit 1; }
out=$(cd "$out" && pwd)
py=${PYTHON:-python3}

for seed in 26 27 28; do
    dir="$out/seed$seed"
    warmups=3
    if [[ $seed != 26 ]]; then
        warmups=0
        for bg in web best; do
            mkdir -p "$dir/$bg"
            cp "$out/seed26/$bg/ewma_bid_cdf.txt" "$dir/$bg/"
        done
    fi
    "$here/run.sh" --seed "$seed" --warmups "$warmups" --out "$dir" --no-plot

    # run.sh can finish even when a background simulation failed.
    "$py" - "$dir" <<'PY'
import csv
import sys
from pathlib import Path

directory = Path(sys.argv[1])
if 'FAILED' in (directory / 'run.log').read_text():
    sys.exit(f"Simulation failed. Check {directory}/run.log")
schemes = 'pfabric homa ndp dctcp d2tcp reno dmart_fifo dmart_prio'.split()
expected = sorted((bg, scheme) for bg in ('web', 'best') for scheme in schemes)
with (directory / 'summary.csv').open() as f:
    rows = [r for r in csv.DictReader(f) if not r['variant'].startswith('warm')]
if sorted((r['job'], r['scheme']) for r in rows) != expected or not all(
        0 <= float(r['slo_miss_pct'] or 'nan') <= 100 for r in rows):
    sys.exit(f"Incomplete SLO results. Check {directory}/summary.csv and run.log")
PY
done

"$py" "$here/plot.py" "$out/seed26" "$out/seed27" "$out/seed28" | tee "$out/compare_to_paper.txt"
echo "Three-seed plot: $out/seed26/fig11.pdf"
