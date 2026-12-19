#!/bin/bash

DEST_DIR="src/internet/model/"
TYPE0=0
TYPE1=1
TYPE2=2
TYPE3=3
TYPE4=4
TYPE5=5
TYPE6=6
TYPE7=7
TYPE8=8
TYPE9=9
LOG_FILE="log_conv.txt"
LOG_FILE_HOMA="log_homa.txt"
LOG_FILE_NDP="log_ndp.txt"
LOG_FILE_MART="log_nmart.txt"
LOG_FILE_PMART="log_npmart.txt"
LOG_FILE_PFAB="log_pfab.txt"
LOG_FILE_SINC="log_sinc.txt"
epoch=0

#python3 scripts/plot_bid.py 0 1
#python3 scripts/bid_dp.py

# seed,load,sh,dl,cl,fl,sl,burst,hotspot  (from scripts/drift_trace.py)
while IFS=',' read -r seed load sh dl cl fl sl is_burst is_hp junk
do
    epoch=$((epoch + 1))
    echo "EPOCH - ${epoch} -------------------------------------------------------------------"
    echo "----------------------------------------------------------------------------"
    echo "----------------------------------------------------------------------------"

    #echo "HOMA ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE7} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE_HOMA}"
    #echo "NDP ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE9} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE_NDP}"
    echo "PFABRIC ************"
    ./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE1} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE_PFAB}"
    #echo "DCTCP ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE4} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE}"
    #echo "Reno ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE0} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE}"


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
    ./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE6} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_bursts=1 --slo_test=0 > "${LOG_FILE_SINC}"

    echo "MARKET ************"
    ./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE2} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --debug=1 --num_bursts=1 --slo_test=0 --queue_type=0 > "${LOG_FILE_MART}"

    #echo "MARKET(PIFO) ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE2} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --debug=1 --num_bursts=1 --slo_test=0 --queue_type=1 > "${LOG_FILE_PMART}"
    #python3 scripts/plot_bid.py 0 1
    #python3 scripts/bid_dp.py
    #echo "MARKET (PIFO) ************"
    #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${load} --test_type=${TYPE2} --seed=${seed} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --debug=1 --num_bursts=1 --slo_test=0 --queue_type=1 > "${LOG_FILE_PMART}"



done < workload_drift_trace.csv
