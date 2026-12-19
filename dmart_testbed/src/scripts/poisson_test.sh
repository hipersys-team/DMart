#!/usr/bin/env bash
# From experiment/: sudo ./poisson_test.sh FLOW_COUNT "$START" [options]
set -euo pipefail
if (( $# < 2 )); then
    echo 'Usage: sudo ./poisson_test.sh FLOW_COUNT START_EPOCH [--load .3] [--mode dmart|reno|cubic|dctcp] [--scale 1] [--seed 1] [--threads 8] [--bwint 100] [--host NAME] [--out runs/NAME]' >&2
    exit 2
fi
COUNT="$1"; START="$2"; shift 2
HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$HERE/poisson_test.py" "$COUNT" "$START" "$@"
