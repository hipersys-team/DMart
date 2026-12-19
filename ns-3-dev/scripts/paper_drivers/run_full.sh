#!/bin/bash
# Run ALL baselines on market-simulator-fattree-testflow.cc.
# The Market baseline is COMMENTED OUT here: run it with scripts/run_market.sh
# (same trace file, so scenario indices line up); collect_metrics below picks
# its logs up from market_runs/. Baselines run in parallel, one core each.
#
# Usage:   ./scripts/run_full.sh [config_file]   (default: scripts/run_full_trace.csv)
#
# Config file: one run per line (lines starting with # are skipped):
#   seed,load,sh,dl,cl,fl,sl,burst,hotspot,num_flows,budget[,iters]
#        [,w_sl,w_dl]
# Best effort (bl) is the remainder: 1 - dl - cl - fl - sl.
# budget: market budget in dollars PER AUCTION SLOT. Each flow's total budget
# is this rate times its size in slots -- the unit the market bills in, so
# every flow gets the same headroom over its expected cost regardless of size.
# > 0 enables the guild table bank / smooth SRPT spend curve (regenerated
# each training epoch); empty/0 = legacy tables.
# iters (optional, default 1): market/DP fixed-point iterations for this
# scenario; the measured market run is the last iteration. Use >1 when the
# workload mix/load differs from the previous line so prices re-settle.
# w_sl,w_dl (optional): BASE REWARDS handed straight to each DP, bypassing
# budget inversion. w_sl is the SRPT stall penalty, which bid_dp.py shapes by
# (1 - 0.9*fs/max_fct) so the bid escalates as remaining size shrinks; w_dl is
# the terminal reward the deadline DP grants for meeting the deadline. Empty
# falls back to the script defaults below. Coflow has no DP fit and fairness
# self-calibrates from the price signature, so neither takes a base reward.
# SLO mode: if scripts/slo_targets.csv exists, the guild inverts the operator
# SLO targets ONCE per scenario for any w_sl/w_dl column left EMPTY in the
# trace; explicit trace rewards always win.
#
# Cold start: if ewma_bid_cdf.txt is missing, a uniform price prior is
# seeded and WARMUP market/DP fixed-point iterations are run before the
# baselines (EWMA gamma=0.8 -> prior influence is <1% after 3 iterations).

# always run from the ns-3 root, wherever the script is invoked from
cd "$(dirname "$0")/../.." || exit 1   # ns-3 root

SIM="scratch/market-simulator-fattree-testflow.cc"
DEST_DIR="src/internet/model/"
SINC_DIR="sincronia/simulator/onlinesim"
CONFIG="${1:-scripts/paper_drivers/run_full_trace.csv}"
OUT="full_runs"

REWARD=80000
penalty0=400
penalty1=400
STOP=4
LMAX="${LMAX:-1e9}"   # local Lipschitz bound for policy updates (effectively off)

# test types in testflow.cc
TYPE_RENO=0
TYPE_PFABRIC=1
TYPE_MARKET=2
TYPE_D2TCP=3
TYPE_DCTCP=4
TYPE_PQ=5          # pFabric with limited priorities (thresholds from get_thresh.py)
TYPE_SINCRONIA=6
TYPE_HOMA=7
TYPE_XPASS=8

export MPLBACKEND=Agg   # keep plot_bid.py / RL_*.py from opening windows

mkdir -p "${OUT}"

# bare filenames are looked up in scripts/ too
if [ ! -f "${CONFIG}" ] && [ -f "scripts/paper_drivers/${CONFIG}" ]; then
    CONFIG="scripts/paper_drivers/${CONFIG}"
fi

if [ ! -f "${CONFIG}" ]; then
    echo "ERROR: config file '${CONFIG}' not found"
    exit 1
fi

# --- Cold start: no market price history yet -------------------------------
if [ ! -s ewma_bid_cdf.txt ]; then
    echo "No ewma_bid_cdf.txt found - seeding uniform price prior"
    # Full clean slate: the Lipschitz deploy BLENDS each fresh fit into the
    # previously deployed table, so stale tables + monitor snapshots would
    # drag the old operating point into every iteration of the new market.
    # With these gone, the first deployment takes the fresh fit verbatim.
    echo "  (also clearing deployed policy tables and Lipschitz state)"
    rm -rf .lipschitz_state
    rm -f "${DEST_DIR}"dl_bid_strategy_0.csv \
          "${DEST_DIR}"srpt_bid_strategy_0.csv \
          "${DEST_DIR}"srpt_bid_strategy_1.csv \
          "${DEST_DIR}"fair_bid_strategy.csv
    python3 -c "
import numpy as np
b = np.arange(0, 1200)
np.savetxt('ewma_bid_cdf.txt', np.column_stack((b, (b + 1) / 1200.0)),
           delimiter=',', fmt='%.2f')
"
fi

deploy () {
    # Lipschitz-gated deployment: accepts or damps the candidate policy so
    # the deployed trajectory stays L_max-Lipschitz w.r.t. the price signature
    python3 scripts/lipschitz_monitor.py "$1" "${DEST_DIR}$1" \
        --lmax "${LMAX}" --fmt "$2" --log "${OUT}/lipschitz_log.csv"
    rm -f "$1"
}

# echo the end-of-run metric summary of a log to the console
show_summary () {
    grep -hE "Noted flows|Noted SRPT flows|Noted deadline flows|Total coflows" "$1" \
        || echo "  WARN: no metric summary in $1"
}

# average market price of the current EWMA price signature
# (same formula as the legacy scripts: sum_k (F_k - F_{k-1}) * bid_k)
avg_price () {
    python3 -c "
import numpy as np
d = np.loadtxt('ewma_bid_cdf.txt', delimiter=',')
F = np.insert(d[:, 1], 0, 0.0)
print('{:.2f}'.format(float(np.sum(np.diff(F) * d[:, 0]))))
" 2>/dev/null || echo "n/a"
}

train_market_policies () {
    # DP refresh from the current ewma_bid_cdf.txt (same steps as run_drift.sh)
    python3 scripts/plot_bid.py "$1"

    # Regenerate the guild table bank against the fresh price CDF, only for
    # budget-based admission. With budget=0 (the base-w mode) the sockets take
    # the legacy single-table path and the base rewards below are the only
    # entitlement input.
    if [ "$(echo "${budget} > 0" | bc -l)" = "1" ]; then
        python3 scripts/bid_dp.py bank --n-tables 8
    fi

    # w_dl is the DP's terminal reward for meeting the deadline
    # (bid_dp.py is the canonical DP; RL_deadline.py mirrors it)
    python3 scripts/bid_dp.py deadline --id 0 --w "${w_dl}"
    deploy dl_bid_strategy_0.csv '%.0f'

    # w_sl is the base stall penalty; --shaped applies the legacy
    # (1 - 0.9*fs/max_fct) ramp so the bid escalates as remaining size shrinks
    python3 scripts/bid_dp.py srpt --id 0 --w "${w_sl}" --shaped
    deploy srpt_bid_strategy_0.csv '%.1f'

    python3 scripts/bid_dp.py srpt --id 1 --w "${w_sl}" --shaped
    deploy srpt_bid_strategy_1.csv '%.1f'

    python3 scripts/bid_dp.py fair
    deploy fair_bid_strategy.csv '%.4f'
}

i=0
while IFS=',' read -r seed load sh dl cl fl sl is_burst is_hp nflows budget iters w_sl w_dl junk
do
    # skip blank lines and comments
    [ -z "${seed}" ] && continue
    case "${seed}" in \#*) continue ;; esac
    [ -z "${budget}" ] && budget=0
    [ -z "${iters}" ] && iters=1
    # Reward precedence per class: explicit trace w  >  SLO inversion  >
    # script default. A reward typed into the trace is always deployed as-is;
    # the guild only computes rewards for columns left EMPTY, and only if the
    # operator declared SLO targets. Inversion runs ONCE per scenario against
    # the current price signature and stays fixed across all market
    # iterations (adaptive/damped reward updates are deliberately off).
    if [ -f scripts/slo_targets.csv ] && { [ -z "${w_sl}" ] || [ -z "${w_dl}" ]; }; then
        rm -f slo_rewards.csv   # exact inversion, no state carried over
        python3 scripts/bid_dp.py slo --spec scripts/slo_targets.csv --eta 1.0
        if [ -z "${w_sl}" ]; then
            v=$(awk -F, '$1=="srpt"{print $2}' slo_rewards.csv 2>/dev/null)
            [ -n "${v}" ] && w_sl="${v}"
        fi
        if [ -z "${w_dl}" ]; then
            v=$(awk -F, '$1=="deadline"{print $2}' slo_rewards.csv 2>/dev/null)
            [ -n "${v}" ] && w_dl="${v}"
        fi
    fi
    [ -z "${w_sl}" ] && w_sl="${penalty0}"
    [ -z "${w_dl}" ] && w_dl="${REWARD}"

    bl=$(echo "1 - $dl - $cl - $fl - $sl" | bc -l)
    # seed is appended per invocation: market warmup iterations use different
    # seeds so the price fixed point isn't fitted to the measured sample path
    ARGS="--load=${load} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_flows=${nflows} --flow_budget=${budget} --stop=${STOP}"
    echo " "
    echo "run ${i}: seed=${seed} load=${load} sh=${sh} dl=${dl} cl=${cl} fl=${fl} sl=${sl} bl=${bl} burst=${is_burst} hp=${is_hp} num_flows=${nflows} budget=${budget} iters=${iters}"
    echo "  base rewards: w_srpt=${w_sl} (stall penalty) w_dl=${w_dl} (terminal reward)"
    echo "--------------------------------------------------"

    : > "${OUT}/run${i}_train.txt"

    # Market baseline is run separately via scripts/run_market.sh (logs in
    # market_runs/; same trace file keeps the run indices aligned).
    #echo "MARKET ************"
    ## Iterate run -> train so the LAST (measured) run uses policies fitted to
    ## this scenario's own price signature; check lipschitz_log.csv to confirm
    ## the Wasserstein distance has decayed by the final iteration.
    #for it in $(seq 1 "${iters}"); do
    #    # warmups on shifted seeds; the last (measured) run on the trace seed
    #    wseed=${seed}
    #    [ "${it}" -lt "${iters}" ] && wseed=$((seed + 1000 + it))
    #    [ "${iters}" -gt 1 ] && echo "  market/DP fixed-point iteration ${it}/${iters} (seed ${wseed})"
    #    ./ns3 run ${SIM} -- ${ARGS} --seed=${wseed} --test_type=${TYPE_MARKET} > "${OUT}/run${i}_market.txt" 2>&1
    #    # every iteration's metrics, so convergence (or divergence) of the
    #    # fixed point is visible instead of only the final measured run
    #    show_summary "${OUT}/run${i}_market.txt"
    #    train_market_policies "${i}" >> "${OUT}/run${i}_train.txt" 2>&1
    #    echo "  avg market price after iteration ${it}: $(avg_price)"
    #    # run<i>_market.txt is overwritten each iteration and ends up holding
    #    # the last (measured) run; keep a per-iteration copy of the others
    #    if [ "${iters}" -gt 1 ] && [ "${it}" -lt "${iters}" ]; then
    #        cp "${OUT}/run${i}_market.txt" "${OUT}/run${i}_market_it${it}.txt"
    #    fi
    #done

    # pfabric runs first and alone: it (re)builds the binary if needed, and
    # PQ's queue thresholds are computed from its flow-size trace
    echo "PFABRIC ************"
    ./ns3 run ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_PFABRIC} > "${OUT}/run${i}_pfabric.txt" 2>&1
    show_summary "${OUT}/run${i}_pfabric.txt"

    # size thresholds for the 8 PQ queues, from the flow-size trace of the
    # pfabric run just above (written to results/AITraces/flowsize_trace.txt)
    python3 get_thresh.py >> "${OUT}/run${i}_train.txt" 2>&1

    # Remaining baselines are independent single-threaded processes: run them
    # concurrently, one core each. --no-build avoids cmake lock contention
    # (the pfabric run above already built the binary). They all rewrite
    # results/AITraces/* concurrently, but nothing consumes those traces after
    # get_thresh above, so the races are harmless.
    echo "RENO + PQ + DCTCP + HOMA + EXPRESSPASS (parallel) ************"
    ./ns3 run --no-build ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_RENO}  > "${OUT}/run${i}_reno.txt" 2>&1 &
    ./ns3 run --no-build ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_PQ}    > "${OUT}/run${i}_pq.txt" 2>&1 &
    ./ns3 run --no-build ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_DCTCP} > "${OUT}/run${i}_dctcp.txt" 2>&1 &
    ./ns3 run --no-build ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_HOMA}  > "${OUT}/run${i}_homa.txt" 2>&1 &
    ./ns3 run --no-build ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_XPASS} > "${OUT}/run${i}_xpass.txt" 2>&1 &
    wait

    echo "RENO ************"
    show_summary "${OUT}/run${i}_reno.txt"
    echo "PRIORITY-QUEUEING ************"
    show_summary "${OUT}/run${i}_pq.txt"

    # Sincronia consumes the coflow/flowtype traces of the pfabric run
    # (same pipeline as run_drift.sh)
    #if [ ! -s "results/AITraces/cflow_trace.txt" ]; then
    #    echo "ERROR: cflow_trace.txt is empty or missing! Skipping Sincronia."
    #    exit 1
    #fi
    #mv -f results/AITraces/cflow_trace.txt "${SINC_DIR}"
    #mv -f results/AITraces/flowtype_trace.txt "${SINC_DIR}"
    #sync
    #sleep 1

    #echo "Sincronia flowsim ************"
    #cd "${SINC_DIR}"
    #if ./run_simp.sh >> "../../../${OUT}/run${i}_train.txt" 2>&1; then
    #    echo "coflow ordering computed (log: ${OUT}/run${i}_train.txt)"
    #else
    #    echo "WARN: run_simp.sh failed - Sincronia (ns3) will use stale ordering (see ${OUT}/run${i}_train.txt)"
    #fi
    #cd ../../../

    #echo "Sincronia (ns3) ************"
    #./ns3 run ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_SINCRONIA} > "${OUT}/run${i}_sincronia.txt" 2>&1
    #show_summary "${OUT}/run${i}_sincronia.txt"

    #echo "D2TCP ************"
    #./ns3 run ${SIM} -- ${ARGS} --seed=${seed} --test_type=${TYPE_D2TCP} > "${OUT}/run${i}_d2tcp.txt" 2>&1
    #show_summary "${OUT}/run${i}_d2tcp.txt"

    echo "DCTCP ************"
    show_summary "${OUT}/run${i}_dctcp.txt"
    echo "HOMA ************"
    show_summary "${OUT}/run${i}_homa.txt"
    echo "EXPRESSPASS ************"
    show_summary "${OUT}/run${i}_xpass.txt"

    # One row per scenario in each summary_<metric>.csv (column per baseline).
    # Market logs come from run_market.sh's output dir; the column is empty if
    # that scenario hasn't been run there yet.
    python3 scripts/collect_metrics.py --sno "${i}" --outdir "${OUT}" \
        Market="market_runs/run${i}_market.txt" \
        pfabric="${OUT}/run${i}_pfabric.txt" \
        PQ="${OUT}/run${i}_pq.txt" \
        DCTCP="${OUT}/run${i}_dctcp.txt" \
        D2TCP="${OUT}/run${i}_d2tcp.txt" \
        Sincronia="${OUT}/run${i}_sincronia.txt" \
        Homa="${OUT}/run${i}_homa.txt" \
        Expresspass="${OUT}/run${i}_xpass.txt" \
        Reno="${OUT}/run${i}_reno.txt"

    i=$((i + 1))

done < "${CONFIG}"

echo " "
echo "All runs done. Logs in ${OUT}/"
