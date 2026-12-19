#!/bin/bash
# run from anywhere; everything below is relative to the ns-3 root
cd "$(dirname "$0")/../.." || exit 1

NUM_RUNS=3
DEST_DIR="src/internet/model/"
load=0.9
TYPE0=0
TYPE1=1
TYPE2=2
TYPE3=3
TYPE4=4
TYPE5=5
TYPE6=6
LOG_FILE="log_conv.txt"
seedi=4
penalty0=400
penalty1=400
REWARD=70000

#python3 scripts/plot_bid.py "${SETT}"
#

echo "Seed : ${seedi}"

echo "Beginning MArket training ******"
for i in $(seq 1 $NUM_RUNS); do
    echo "${i}"
    #SETT=$(( ${i} % 2 ))
    echo "${SETT}"

    echo "Seeding ************"
    ./ns3 run scratch/market-simulator-fattree-testflow.cc -- --load=${load} --test_type=${TYPE2} --seed=$(( ${i} + 95)) > "${LOG_FILE}"

    # market loop: observed prices -> global price CDF -> re-fit all policies (bid_dp.py is the canonical fitter;

    # the original run used the legacy RL_deadline.py / RL_srpt.py, see README.md)

    python3 scripts/plot_bid.py "${i}" 1

    python3 scripts/bid_dp.py --mode default --outdir src/internet/model
done


echo "MARKET ************"
./ns3 run scratch/market-simulator-fattree-testflow.cc -- --load=${load} --test_type=${TYPE2} --seed=${seedi} > "${LOG_FILE}"


python3 scripts/plot_bid.py 0 1

python3 scripts/bid_dp.py --mode default --outdir src/internet/model
echo "PFABRIC ************"
./ns3 run scratch/market-simulator-fattree-testflow.cc -- --load=${load} --test_type=${TYPE1} --seed=${seedi} > "${LOG_FILE}"
