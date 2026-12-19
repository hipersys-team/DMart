#!/usr/bin/env bash
# closed_loop_market.sh — Closed-loop CDF-sampled experiment with Market TCP
#
# Runs NUM_FLOWS flows sequentially (one completes before the next starts).
# Flow sizes are sampled from a CDF file.  SRPT bidding with BID TCP option.
#
# Usage:
#   ./closed_loop_market.sh SERVER_IP SERVER_PORT NUM_FLOWS CDF_FILE OUT_FILE \
#                           [LINK_GBPS] [SEED]
#
# Arguments:
#   SERVER_IP    IP of receiver running:  sudo ../host/flow_gen --server SERVER_PORT
#   SERVER_PORT  TCP port on receiver
#   NUM_FLOWS    Number of flows to run (closed-loop, one at a time)
#   CDF_FILE     CDF file: each line is  <size_bytes>  <cumulative_prob>
#                Lines starting with '#' are comments and are ignored.
#   OUT_FILE     CSV output file (created/overwritten)
#   LINK_GBPS    Link speed for normalised-FCT denominator (default: 10)
#   SEED         RNG seed for CDF sampling (default: current epoch second)
#
# Prerequisites:
#   • bid_loader running on THIS host:     sudo ../host/bid_loader &
#   • bid_loader running on RECEIVER host: sudo ../host/bid_loader &
#   • Receiver running:  sudo ../host/flow_gen --server SERVER_PORT
#
# Output file columns:
#   flow_id, size_bytes, fct_us, nfct
#
# normalised FCT (nfct) = FCT_us / (size_bytes * 8 / link_bps * 1e6)
#   = FCT_us * link_bps / (size_bytes * 8 * 1e6)
# A value of 1.0 means the flow completed in exactly its ideal wire time;
# higher values indicate queuing / congestion overhead.

set -euo pipefail

# ── Arguments ─────────────────────────────────────────────────────────────
SERVER_IP="${1:?Usage: $0 SERVER_IP SERVER_PORT NUM_FLOWS CDF_FILE OUT_FILE [LINK_GBPS] [SEED]}"
SERVER_PORT="${2:?}"
NUM_FLOWS="${3:?}"
CDF_FILE="${4:?}"
OUT_FILE="${5:?}"
LINK_GBPS="${6:-10}"
SEED="${7:-0}"

# ── Validate ──────────────────────────────────────────────────────────────
[[ -f "$CDF_FILE" ]]   || { echo "ERROR: CDF file not found: $CDF_FILE"; exit 1; }
[[ -x ../host/flow_gen ]]    || { echo "ERROR: ../host/flow_gen not found. Run: make -C ../host"; exit 1; }

RB_PIN="/sys/fs/bpf/bid/maps/bid_event_rb"
sudo -n test -f "$RB_PIN" 2>/dev/null \
    || { echo "ERROR: $RB_PIN not found — is bid_loader running? (sudo ../host/bid_loader &)"; exit 1; }

# ── Setup ─────────────────────────────────────────────────────────────────
if [[ "$SEED" -eq 0 ]]; then
    SEED=$(date +%s)
fi

# Link bandwidth in bits/s (for NFCT denominator)
LINK_BPS=$(awk "BEGIN { printf \"%.0f\", $LINK_GBPS * 1e9 }")

echo "════════════════════════════════════════════════════════════════"
echo "  Market TCP Closed-Loop Experiment"
echo "  Server  : $SERVER_IP:$SERVER_PORT"
echo "  Flows   : $NUM_FLOWS  (closed-loop, sequential)"
echo "  CDF     : $CDF_FILE"
echo "  Link    : ${LINK_GBPS} Gbps  (NFCT denominator)"
echo "  Seed    : $SEED"
echo "  Output  : $OUT_FILE"
echo "════════════════════════════════════════════════════════════════"

# ── Write output headers ──────────────────────────────────────────────────
{
    printf "# Market TCP Closed-Loop Experiment\n"
    printf "# Server: %s:%s  Flows: %s  CDF: %s\n" \
           "$SERVER_IP" "$SERVER_PORT" "$NUM_FLOWS" "$CDF_FILE"
    printf "# Link: %s Gbps  Seed: %s  Started: %s\n" \
           "$LINK_GBPS" "$SEED" "$(date)"
    printf "flow_id,size_bytes,fct_us,nfct\n"
} > "$OUT_FILE"

# Bandwidth CSV: one row per sampling interval per flow.
# Columns: ts_us (flow-relative), flow_id, flowid, bytes, interval_us, win
BW_CSV="${OUT_FILE%.csv}_bw.csv"
printf "ts_us,flow_id,flowid,bytes,interval_us,win\n" > "$BW_CSV"

# ── Sample all flow sizes from CDF upfront ────────────────────────────────
TMP_SIZES=$(mktemp)
awk -v seed="$SEED" -v nflows="$NUM_FLOWS" '
    BEGIN { srand(seed); FS="[,[:space:]]+" }
    /^[[:space:]]*#/ || NF < 2 { next }
    {
        npts++
        csizes[npts] = $1 + 0
        cprobs[npts] = $2 + 0
    }
    END {
        if (npts == 0) { print "ERROR: CDF file has no data rows" > "/dev/stderr"; exit 1 }
        for (i = 1; i <= nflows; i++) {
            u = rand()
            sz = csizes[npts]          # default: largest size
            for (j = 1; j <= npts; j++) {
                if (u <= cprobs[j]) {
                    if (j == 1) {
                        sz = csizes[1]
                    } else {
                        # linear interpolation between brackets
                        frac = (cprobs[j] > cprobs[j-1]) \
                               ? (u - cprobs[j-1]) / (cprobs[j] - cprobs[j-1]) \
                               : 0
                        sz = int(csizes[j-1] + frac * (csizes[j] - csizes[j-1]))
                        if (sz < 1) sz = 1
                    }
                    break
                }
            }
            print sz
        }
    }
' "$CDF_FILE" > "$TMP_SIZES" || { echo "ERROR: CDF sampling failed"; rm -f "$TMP_SIZES"; exit 1; }

# ── Run flows in closed-loop ──────────────────────────────────────────────
# now_us: microseconds since epoch (Linux date)
now_us() { date +%s%N | awk '{printf "%d", $1/1000}'; }

FLOW_ID=0
ERRORS=0
EXP_START_US=$(now_us)   # experiment epoch – used to make ts_us experiment-relative

while IFS= read -r SIZE; do
    FLOW_ID=$((FLOW_ID + 1))
    FLOW_SEED=$((SEED + FLOW_ID))   # distinct seed per flow; experiment is reproducible

    printf "  [%4d/%d] size=%d B ... " "$FLOW_ID" "$NUM_FLOWS" "$SIZE"

    # Offset of this flow's start from the experiment start (µs).
    # Adding this to each row's ts_us converts flow-relative time to
    # experiment-relative time so flows appear sequentially on the plot.
    FLOW_OFFSET_US=$(( $(now_us) - EXP_START_US ))

    # Run one flow; wait for it to finish (closed-loop property).
    # Write bandwidth samples to a temp file; flow_gen always starts flow_id at 0,
    # so we rewrite it to the shell FLOW_ID and add the experiment time offset
    # before appending to the shared BW_CSV.
    TMP_BW=$(mktemp)
    FLOW_OUT=$(sudo ../host/flow_gen --client "$SERVER_IP" "$SERVER_PORT" "$SIZE" \
                   --srpt --seed "$FLOW_SEED" \
                   --bwlog "$TMP_BW" --bwint 1000 2>&1) || true

    # Append bandwidth samples: skip header, rewrite flow_id, shift ts_us.
    if [[ -s "$TMP_BW" ]]; then
        awk -F',' -v fid="$FLOW_ID" -v off="$FLOW_OFFSET_US" \
            'NR > 1 { $1 = $1 + off; $2 = fid; print }' \
            OFS=',' "$TMP_BW" >> "$BW_CSV"
    fi
    rm -f "$TMP_BW"

    # Parse FCT from flow_gen output line:
    #   "[  0] fid=NNN n=1  size=NNN B  FCT=NNN us  WIN=N(N%) LOSE=N"
    # Note: FCT field uses %7ld so there may be leading spaces — allow them.
    FCT=$(printf '%s\n' "$FLOW_OUT" \
          | sed -n 's/.*FCT=[[:space:]]*\([0-9][0-9]*\) us.*/\1/p' | tail -1)
    SIZE_ACTUAL=$(printf '%s\n' "$FLOW_OUT" \
                  | sed -n 's/.*size=[[:space:]]*\([0-9][0-9]*\) B.*/\1/p' | tail -1)

    if [[ -z "$FCT" || "$FCT" -eq 0 ]]; then
        printf "FAILED (no FCT in output)\n"
        printf "%s,%s,0,0.0000\n" "$FLOW_ID" "$SIZE" >> "$OUT_FILE"
        ERRORS=$((ERRORS + 1))
        continue
    fi

    # Use actual transmitted size if available; fall back to requested SIZE
    SIZE_FOR_NFCT="${SIZE_ACTUAL:-$SIZE}"

    # Normalised FCT = FCT_us * link_bps / (size_bytes * 8 * 1e6)
    NFCT=$(awk "BEGIN {
        printf \"%.4f\", ($FCT + 0.0) * $LINK_BPS / (($SIZE_FOR_NFCT + 0.0) * 8.0 * 1000000.0)
    }")

    printf "FCT=%s us  NFCT=%s\n" "$FCT" "$NFCT"
    printf "%s,%s,%s,%s\n" "$FLOW_ID" "$SIZE_FOR_NFCT" "$FCT" "$NFCT" >> "$OUT_FILE"

done < "$TMP_SIZES"
rm -f "$TMP_SIZES"

# ── Summary ───────────────────────────────────────────────────────────────
echo ""
echo "════════════════════════════════════════════════════════════════"
echo "  Summary"
echo "════════════════════════════════════════════════════════════════"

SUMMARY=$(awk -F',' '
    function pct(arr, cnt, p,    idx) {
        idx = int(cnt * p / 100 + 0.5)
        if (idx < 1) idx = 1
        if (idx > cnt) idx = cnt
        return arr[idx]
    }
    /^#/ || /^flow_id/ { next }
    NF >= 4 && $3 > 0 {
        n++
        fct[n]  = $3 + 0
        nfct[n] = $4 + 0
        sum_fct  += fct[n]
        sum_nfct += nfct[n]
        if (n == 1 || fct[n] < min_fct) min_fct = fct[n]
        if (fct[n] > max_fct) max_fct = fct[n]
    }
    END {
        if (n == 0) { print "No successful flows."; exit }

        # Insertion sort FCT array for percentiles
        for (i = 2; i <= n; i++) {
            kf = fct[i]; kn = nfct[i]
            j = i - 1
            while (j >= 1 && fct[j] > kf) {
                fct[j+1]  = fct[j]
                nfct[j+1] = nfct[j]
                j--
            }
            fct[j+1]  = kf
            nfct[j+1] = kn
        }

        printf "  Flows OK     : %d\n", n
        printf "  FCT  mean    : %10.0f us\n", sum_fct  / n
        printf "  FCT  min     : %10.0f us\n", min_fct
        printf "  FCT  p50     : %10.0f us\n", pct(fct, n, 50)
        printf "  FCT  p95     : %10.0f us\n", pct(fct, n, 95)
        printf "  FCT  p99     : %10.0f us\n", pct(fct, n, 99)
        printf "  FCT  max     : %10.0f us\n", max_fct
        printf "  NFCT mean    : %14.4f\n",    sum_nfct / n
        printf "  NFCT p50     : %14.4f\n",    pct(nfct, n, 50)
        printf "  NFCT p95     : %14.4f\n",    pct(nfct, n, 95)
        printf "  NFCT p99     : %14.4f\n",    pct(nfct, n, 99)
    }
' "$OUT_FILE")

echo "$SUMMARY"

# Append summary block to output file
{
    printf "\n# ── Summary ──\n"
    printf "%s\n" "$SUMMARY"
    printf "# Errors: %d\n" "$ERRORS"
    printf "# Finished: %s\n" "$(date)"
} >> "$OUT_FILE"

echo ""
echo "Results saved to:   $OUT_FILE"
echo "Bandwidth log:      $BW_CSV"
echo "  Plot: python3 plot_bw.py $BW_CSV"
[[ "$ERRORS" -gt 0 ]] && echo "WARNING: $ERRORS flow(s) failed — check output for zero-FCT rows."
