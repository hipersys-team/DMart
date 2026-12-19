#!/bin/bash
# run from anywhere; everything below is relative to the ns-3 root
cd "$(dirname "$0")/../.." || exit 1

NUM_RUNS=4
DEST_DIR="src/internet/model/"
LOAD=0.9
TYPE0=0
TYPE1=1
TYPE2=2
TYPE3=3
TYPE4=4
TYPE5=5
TYPE6=6
LOG_FILE="log_conv.txt"
LOG_FILE2="log_conv2.txt"
LOG_FILE3="log_conv3.txt"
seedi=4
penalty0=400
penalty1=400
REWARD=80000
stime=4


mkdir -p drift_runs_conc
i=0

while IFS=',' read -r seed load sh dl cl is_burst is_hp junk
do
    sl=$(echo "1 - $cl - $dl" | bc -l)
    echo " "
    echo "seed=$seed load=$load sh=$sh dl=$dl cl=$cl sl=$sl burst=$is_burst hp=$is_hp"
    echo "--------------------------------------------------"
    # Example: call ns-3

    echo "Market ************"
    ./ns3 run scratch/market-simulator-fattree-workloaddrift.cc -- --load=${load} --test_type=${TYPE2} --seed=${seed} --dl=${dl} --cl=${cl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} > "${LOG_FILE}"

    # market loop: observed prices -> global price CDF -> re-fit all policies (bid_dp.py is the canonical fitter;

    # the original run used the legacy RL_deadline.py / RL_srpt.py, see README.md)

    python3 scripts/plot_bid.py "${i}" 1

    python3 scripts/bid_dp.py --mode default --outdir src/internet/model
    echo "PFABRIC ************"
    ./ns3 run scratch/market-simulator-fattree-workloaddrift.cc -- --load=${load} --test_type=${TYPE1} --seed=${seed} --dl=${dl} --cl=${cl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --stop=${stime} > "${LOG_FILE2}"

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
   
   
    echo "Sincronia (ns3) ************"
    ./ns3 run scratch/market-simulator-fattree-workloaddrift.cc -- --load=${load} --test_type=${TYPE6} --seed=${seed} --dl=${dl} --cl=${cl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --stop=${stime} > "${LOG_FILE3}"


    i=$((i + 1))


done < scripts/paper_drivers/workload_drift_trace.csv


