#!/usr/bin/env bash
# DMart artifact: "Getting Started" smoke test (~15-25 min on 4+ cores).
#
# 1. builds ns-3 if needed (10-30 min the first time; skipped if already built)
#    and runs scratch/dmart-example.cc, eleven flows with four objectives on
#    two racks (a few seconds; this is the template for using DMart yourself)
# 2. runs one tiny Fig 12 point: 200 WebSearch flows at 50% load for pFabric,
#    Homa, NDP, DCTCP, TCP-NewReno and the two DMart variants, including one
#    market warm-up iteration (price-CDF update + policy refit)
# 3. prints the metrics table and writes getting_started_out/fig12.pdf
#
# Success looks like: 8 "done <run> in Ns" lines, no "FAILED", a summary.csv
# with one row per run, and DMart (FIFO/Prio) normalized FCT within ~10% of
# pFabric/Homa and clearly below TCP-NewReno (as in Fig 12 of the paper).
set -euo pipefail
cd "$(dirname "$0")"
PY=${PYTHON:-python3}
"$PY" - <<'EOF' || { echo "python3 with numpy, scipy and matplotlib is required (pip install numpy scipy matplotlib)"; exit 1; }
import numpy, scipy, matplotlib
print("python deps ok: numpy", numpy.__version__, "scipy", scipy.__version__, "matplotlib", matplotlib.__version__)
EOF
OUT=${1:-$PWD/getting_started_out}
rm -rf "$OUT"; mkdir -p "$OUT"
t0=$SECONDS
echo "---- 1/2: build ns-3 (skipped if up to date) and run the DMart example ----"
( cd ns-3-dev && "$PY" ./ns3 build > "$OUT/build.log" 2>&1 ) || { echo "ns-3 build failed, see $OUT/build.log"; exit 1; }
# scratch/dmart-example.cc: 2 racks x 4 hosts, 11 flows with four objectives
# (latency, deadline, min-bandwidth, coflow, best effort); prints each flow's
# completion time. Takes a few seconds. docs/USING_DMART.md explains it.
( cd ns-3-dev && "$PY" ./ns3 run --no-build "dmart-example --results=$OUT/example" ) 2>&1 | grep -E '^flow|^DMart|^price' | tee "$OUT/example.txt"
grep -q '^flow' "$OUT/example.txt" || { echo "the DMart example produced no flow results"; exit 1; }
echo
echo "---- 2/2: one tiny Fig 12 point, 7 schemes with one market warm-up ----"
PYTHON=$PY experiments/fig12_single_srpt/run.sh --out "$OUT" --loads "0.5" --flows 200 --warmups 1
echo
echo "---- getting started finished in $((SECONDS - t0)) s ----"
grep -c "FAILED" "$OUT/run.log" >/dev/null 2>&1 && { echo "some runs FAILED, see $OUT/run.log"; exit 1; }
echo "runs:"; grep "done " "$OUT/run.log" | sed 's/^/  /'
echo "summary: $OUT/summary.csv  figure: $OUT/fig12.pdf"
