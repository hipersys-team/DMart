#!/bin/bash
# run from anywhere; everything below is relative to the ns-3 root
cd "$(dirname "$0")/../.." || exit 1

NUM_RUNS=3
DEST_DIR="src/internet/model/"
load=0.7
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
LOG_FILE_MART="log_mart.txt"
LOG_FILE_PMART="log_pmart.txt"
LOG_FILE_PFAB="log_pfab.txt"
seedi=26


echo "Seed : ${seedi}"


#if [ ! -s "results/AITraces/cflow_trace.txt" ]; then
#    echo "ERROR: cflow_trace.txt is empty or missing! Skipping Sincronia."
#    exit 1
#fi	



#DEST_DIR="sincronia/simulator/onlinesim"
#mv -f results/AITraces/cflow_trace.txt  ${DEST_DIR}
#mv -f results/AITraces/flowtype_trace.txt  ${DEST_DIR}
#
#sync
#sleep 1
#
#echo "Sincronia flowsim ************"
#cd sincronia/simulator/onlinesim
#./run_simp.sh
#cd ../../../



#python3 scripts/plot_bid.py 0 1
#python3 scripts/bid_dp.py --mode slo
#python3 scripts/bid_dp.py

echo "Others -------------------------------------------------------------------"
echo "----------------------------------------------------------------------------"
echo "----------------------------------------------------------------------------"

#for ld in 0.9 0.8 0.7 0.6 0.5; do   # baseline loop (body fully commented out in the original; loop header commented to make the script parse)
    #echo "Load ${ld} --------------------------------------"
    #echo "HOMA ************"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE7} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE_HOMA}"
    #echo "NDP ********"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE9} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE_NDP}"
    #echo "PFABRIC ****"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE1} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE_PFAB}"
    #echo "DCTCP ******"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE4} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE}"
    #echo "D2CTCP *****"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE3} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE}"
    #echo "Reno *******"
    #./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE0} --seed=${seedi} --num_bursts=1 --slo_test=0 > "${LOG_FILE}"
    
#done


echo "MARKEEET -------------------------------------------------------------------"
echo "----------------------------------------------------------------------------"
echo "----------------------------------------------------------------------------"

#echo "Sincronia (ns3) ************"
#./ns3 run scratch/market-simulator-fattree-testflow.cc -- --load=${load} --test_type=${TYPE6} --seed=${seedi} > "${LOG_FILE}"
#python3 scripts/plot_bid.py 0 1
#python3 scripts/bid_dp.py

for ld in 0.9 0.8 0.7 0.6 0.5; do
    echo "Beginning MArket training for LOAD = ${ld} -------------------"
    for i in $(seq 1 $NUM_RUNS); do
        echo "Seeding ${i} ************"
        #echo "HOMA ************"
        #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE7} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE_HOMA}"
        #echo "NDP ************"
        #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE9} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE_NDP}"
        echo "MARKET ************"
        ./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE2} --seed=$(( ${i} + 25)) --debug=1 --num_bursts=1 --slo_test=0 > "${LOG_FILE_MART}"
        #echo "PFABRIC ************"
        #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE1} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE_PFAB}"
        #echo "MARKET(PIFO) ************"
        #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE2} --seed=$(( ${i} + 25)) --debug=1 --num_bursts=1 --slo_test=1 --queue_type=1 > "${LOG_FILE_PMART}"
    	#echo "DCTCP ************"
    	#./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE4} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE}"
    	#echo "D2CTCP ************"
    	#./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE3} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE}"
    	#echo "Reno ************"
        #./ns3 run scratch/market-simulator-fattree-testflow-ndp.cc -- --load=${ld} --test_type=${TYPE0} --seed=$(( ${i} + 25)) --num_bursts=1 --slo_test=1 > "${LOG_FILE}"
        python3 scripts/plot_bid.py "${i}" 1
        #python3 scripts/bid_dp.py --mode slo
        python3 scripts/bid_dp.py
        
    done

    echo "MARKET ************"
    ./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE2} --seed=${seedi} --debug=1 --num_bursts=1 --slo_test=0 > "${LOG_FILE_MART}"
    echo "MARKET (PIFO) ************"
    ./ns3 run scratch/market-simulator-fattree-homogennous_deadline_srpt_mix.cc -- --load=${ld} --test_type=${TYPE2} --seed=${seedi} --debug=1 --num_bursts=1 --slo_test=0 --queue_type=1 > "${LOG_FILE_PMART}"
    
done
