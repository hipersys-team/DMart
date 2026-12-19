#!/bin/bash
# run from anywhere; everything below is relative to the ns-3 root
cd "$(dirname "$0")/../.." || exit 1
#
# run_coflow_trace.sh
#
# For each load in [0.4, 0.5, 0.6, 0.7, 0.8, 0.9]:
#   1. Generate coflow_arrv.txt via fb_traces/fb_trace_gen_cflow_arrv.py
#   2. Run market-simulator-fattree-coflow-trace for each test type
#   3. Save results to results_load<load>_type<type>/
#
# Usage:
#   ./run_coflow_trace.sh [max_coflows]
#
# Optional positional arg:
#   max_coflows : cap passed to fb_traces/fb_trace_gen_cflow_arrv.py (default: all)
#

set -e

SIMULATOR="scratch/market-simulator-fattree-coflow-trace.cc"
TRACE_FILE="coflow_arrv.txt"
LOG_FILE="log_coflow_trace.txt"
SEED=4

# Test types to run (edit as needed)
# 0=Reno  1=pFabric  2=Market  3=D2TCP  4=DCTCP  5=LimitedPrio  6=Sincronia
TYPES=(1)

LOADS=(0.4 0.5 0.6 0.7 0.8 0.9)

MAX_COFLOWS=${1:-}      # optional first arg; empty means "all coflows"

# -----------------------------------------------------------------------
for load in "${LOADS[@]}"; do

    echo ""
    echo "============================================================"
    echo " Load = ${load}"
    echo "============================================================"

    # --- 1. Generate trace ---
    if [ -n "$MAX_COFLOWS" ]; then
        echo "Generating trace: load=${load}  max_coflows=${MAX_COFLOWS}"
        python3 fb_traces/fb_trace_gen_cflow_arrv.py "${load}" "${MAX_COFLOWS}"
    else
        echo "Generating trace: load=${load}  (all coflows)"
        python3 fb_traces/fb_trace_gen_cflow_arrv.py "${load}"
    fi

    if [ ! -s "${TRACE_FILE}" ]; then
        echo "ERROR: ${TRACE_FILE} is empty or missing after generation. Skipping load=${load}."
        continue
    fi

    # Compute stop time = last coflow arrival (ms -> s) + 20 s buffer
    last_arrival_s=$(tail -1 "${TRACE_FILE}" | awk '{printf "%.3f", $2/1000 + 20}')
    echo "Trace generated. Last arrival + buffer = ${last_arrival_s} s  →  using as stop time"

    # --- 2. Run each test type ---
    for type in "${TYPES[@]}"; do

        RESULTS_DIR="results_load${load}_type${type}"
        echo ""
        echo "  Market  results → ${RESULTS_DIR} ---"

        ./ns3 run "${SIMULATOR}" \
            -- \
            --load="${load}" \
            --test_type="${type}" \
            --seed="${SEED}" \
            --stop="${last_arrival_s}" \
            --trace="${TRACE_FILE}" \
            > "${LOG_FILE}" 2>&1

        # Save results for this (load, type) combination
        if [ -d results ]; then
            rm -rf "${RESULTS_DIR}"
            mv results "${RESULTS_DIR}"
            echo "  Results saved to ${RESULTS_DIR}"
        else
            echo "  WARNING: 'results/' directory not found after run."
        fi


    	# In your main script, before ./run_simp.sh
    	if [ ! -s "results/AITraces/cflow_trace.txt" ]; then
    	    echo "ERROR: cflow_trace.txt is empty or missing! Skipping Sincronia."
    	    exit 1
    	fi	
 
    	DEST_DIR="sincronia/simulator/onlinesim"
    	mv -f results/AITraces/cflow_trace.txt  ${DEST_DIR}
    	mv -f results/AITraces/flowtype_trace.txt  ${DEST_DIR}

    	sync
    	sleep 1



    	echo "Sincronia flowsim ************"
    	cd sincronia/simulator/onlinesim
    	./run_simp.sh
    	cd ../../../

        echo ""
        echo "  Sincronia  results → ${RESULTS_DIR} ---"
        ./ns3 run "${SIMULATOR}" \
            -- \
            --load="${load}" \
            --test_type=6 \
            --seed="${SEED}" \
            --stop="${last_arrival_s}" \
            --trace="${TRACE_FILE}" \
            > "${LOG_FILE}" 2>&1


        # Save the log alongside
        #cp "${LOG_FILE}" "${RESULTS_DIR}/log.txt" 2>/dev/null || true

    done

done

echo ""
echo "All runs complete."
