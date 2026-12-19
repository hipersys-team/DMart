#!/bin/bash
# Market-only version of run_full.sh: runs the market/DP fixed-point loop for
# each scenario line and nothing else (no baselines, no Sincronia pipeline).
#
# Usage:   ./scripts/run_market.sh [config_file]   (default: scripts/run_full_trace.csv)
#
# Config file: one run per line (lines starting with # are skipped):
#   seed,load,sh,dl,cl,fl,sl,burst,hotspot,num_flows,budget[,iters]
#        [,w_sl,w_dl[,debug]]
# debug (optional, default 0): 1 = save bid-strategy + CDF PNG plots each
#   iteration (debug_srpt_strategy_*.png, debug_dl_strategy_*.png,
#   debug_ewma_*.png, …) into the ns-3 root directory.
# Best effort (bl) is the remainder: 1 - dl - cl - fl - sl.
# budget: per-flow market budget. Left at 0 in base-w mode, which routes every
# flow through the legacy single bid table driven by w_sl/w_dl below. > 0
# re-enables the guild table bank / SRPT spend curve and budget inversion.
# iters (optional, default 1): market/DP fixed-point iterations for this
# scenario; the measured market run is the last iteration.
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
# Cold start: if ewma_bid_cdf.txt is missing, a uniform price prior is seeded.
#
# Logs go to market_runs/ (separate from full_runs/ so baseline summary CSVs
# are never clobbered).

# always run from the ns-3 root, wherever the script is invoked from
cd "$(dirname "$0")/../.." || exit 1   # ns-3 root

SIM="scratch/market-simulator-fattree-testflow.cc"
DEST_DIR="src/internet/model/"
CONFIG="${1:-scripts/paper_drivers/run_full_trace.csv}"
OUT="market_runs"

REWARD=80000
penalty0=400
penalty1=400
STOP=4
LMAX="${LMAX:-1e9}"     # local Lipschitz bound for policy updates (effectively off)

TYPE_MARKET=2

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

update_prices () {
    # EWMA price-signature refresh (ewma_bid_cdf.txt) from the run just done
    # $1 = run id, $2 = debug flag (0 or 1)
    # Unset Agg backend when debug=1 so plt.show() opens interactive windows
    if [ "${2:-0}" = "1" ]; then
        MPLBACKEND='' python3 scripts/plot_bid.py "$1" "1"
    else
        python3 scripts/plot_bid.py "$1" "0"
    fi
}

fit_policies () {
    # (Re)fit ALL guild policies from the current ewma_bid_cdf.txt. Runs
    # BEFORE every market run, so edits to bid_dp.py / RL_*.py always take
    # effect on the very next run (no stale tables from a previous session).
    local dbg="${1:-0}"

    # Guild table bank + SRPT spend curve, only for budget-based admission.
    # With budget=0 (the base-w mode) the sockets take the legacy single-table
    # path and the base rewards below are the only entitlement input.
    if [ "$(echo "${budget} > 0" | bc -l)" = "1" ]; then
        python3 scripts/bid_dp.py bank --n-tables 8
    fi

    # w_dl is the DP's terminal reward for meeting the deadline
    # (bid_dp.py is the canonical DP; RL_deadline.py mirrors it)
    python3 scripts/bid_dp.py deadline --id 0 --w "${w_dl}" --debug "${dbg}"
    deploy dl_bid_strategy_0.csv '%.0f'

    # w_sl is the base stall penalty; --shaped applies the legacy
    # (1 - 0.9*fs/max_fct) ramp so the bid escalates as remaining size shrinks
    python3 scripts/bid_dp.py srpt --id 0 --w "${w_sl}" --shaped --debug "${dbg}"
    deploy srpt_bid_strategy_0.csv '%.1f'

    python3 scripts/bid_dp.py srpt --id 1 --w "${w_sl}" --shaped --debug "${dbg}"
    deploy srpt_bid_strategy_1.csv '%.1f'

    python3 scripts/bid_dp.py fair
    deploy fair_bid_strategy.csv '%.4f'
}

i=0
while IFS=',' read -r seed load sh dl cl fl sl is_burst is_hp nflows budget iters w_sl w_dl debug junk
do
    # skip blank lines and comments
    [ -z "${seed}" ] && continue
    case "${seed}" in \#*) continue ;; esac
    [ -z "${budget}" ] && budget=0
    [ -z "${iters}" ]  && iters=1
    [ -z "${debug}" ]  && debug=0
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
    # --debug=1 keeps the verbose guild/bidder stdout prints in the run log
    ARGS="--load=${load} --dl=${dl} --cl=${cl} --fl=${fl} --sl=${sl} --sh=${sh} --burst=${is_burst} --hotspot=${is_hp} --num_flows=${nflows} --flow_budget=${budget} --stop=${STOP} --debug=1"
    echo " "
    echo "run ${i}: seed=${seed} load=${load} sh=${sh} dl=${dl} cl=${cl} fl=${fl} sl=${sl} bl=${bl} burst=${is_burst} hp=${is_hp} num_flows=${nflows} budget=${budget} iters=${iters}"
    echo "  base rewards: w_srpt=${w_sl} (stall penalty) w_dl=${w_dl} (terminal reward)"
    echo "--------------------------------------------------"

    echo "MARKET ************"
    : > "${OUT}/run${i}_train.txt"
    # Iterate fit -> run -> price update: the guild (bank + RL fits) always
    # runs BEFORE the market run, so the current bid_dp.py / RL_*.py code is
    # in effect from the first iteration; check lipschitz_log.csv to confirm
    # the Wasserstein distance has decayed by the final iteration.
    for it in $(seq 1 "${iters}"); do
        # warmups on shifted seeds; the last (measured) run on the trace seed
        wseed=${seed}
        [ "${it}" -lt "${iters}" ] && wseed=$((seed + 1000 + it))
        [ "${iters}" -gt 1 ] && echo "  market/DP fixed-point iteration ${it}/${iters} (seed ${wseed})"
        # Unset Agg backend for fit_policies too when debug=1
        if [ "${debug}" = "1" ]; then
            MPLBACKEND='' fit_policies "1" >> "${OUT}/run${i}_train.txt" 2>&1
        else
            fit_policies "0" >> "${OUT}/run${i}_train.txt" 2>&1
        fi
        ./ns3 run ${SIM} -- ${ARGS} --seed=${wseed} --test_type=${TYPE_MARKET} > "${OUT}/run${i}_market.txt" 2>&1
        # every iteration's metrics, so convergence (or divergence) of the
        # fixed point is visible instead of only the final measured run
        show_summary "${OUT}/run${i}_market.txt"
        update_prices "${i}" "${debug}" >> "${OUT}/run${i}_train.txt" 2>&1
        echo "  avg market price after iteration ${it}: $(avg_price)"
        # run<i>_market.txt is overwritten each iteration and ends up holding
        # the last (measured) run; keep a per-iteration copy of the others
        if [ "${iters}" -gt 1 ] && [ "${it}" -lt "${iters}" ]; then
            cp "${OUT}/run${i}_market.txt" "${OUT}/run${i}_market_it${it}.txt"
        fi
    done

    i=$((i + 1))

done < "${CONFIG}"

echo " "
echo "All market runs done. Logs in ${OUT}/"
