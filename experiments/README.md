# Experiments: one directory per paper figure

Every `fig*/run.sh` is self-contained: it builds ns-3 if needed, creates
isolated *job directories* (own bidding-policy tables, price CDF and traces),
runs the baselines in parallel and the DMart market loop sequentially, writes
`out/summary.csv` and `out/<fig>.pdf`, and prints a table of your numbers next
to the paper's (`paper_data/`). `--quick` runs a reduced version first.

| Figure | Directory | Simulator | What it shows | Full cost (32-core server) | `--quick` |
|---|---|---|---|---|---|
| 12 | `fig12` | testflow-ndp | all-latency workload, avg FCT vs load, 7 schemes | ~5 h | 25 min |
| 13 | `fig13` | testflow-ndp (`--cl=1.0`) | all-coflow workload (500 coflows, SEBF bidding), avg CCT vs load | 12-15 h (+Gurobi for Sincronia) | 1-1.5 h |
| 14 | `fig14` | testflow-ndp / homogennous_deadline_srpt_mix | latency + deadline mixes, miss rate and FCT vs load | ~9 h per mix | 25 min |
| 11 | `fig11` | testflow-ndp (`--slo_test=1`) | explicit SLOs on two background markets, % SLO missed | ~2 h per seed | 25 min |
| 15 | `fig15` | workloaddrift | 40 epochs latency+deadline+coflow drift, DMart/pFabric/Sincronia | ~6 h (DMart chain is sequential) | 1.5 h |
| 10, 20 | `fig10` | testflow-ndp | 43 epochs, all four objectives, 7 schemes, CDFs normalized to DCTCP | **~1 day** on one 32-core machine; split `--schemes` across machines | 2 h |

Appendix figures: Fig 18/19 (price convergence) are the `avg_price.txt`
series any DMart chain writes (`fig10/out*/dmart_*/logs/avg_price.txt`);
Fig 21 and Fig 23 have no as-run record and are not claimed; Fig 16/17/22
are hardware results, see `../dmart_testbed/README.md`.

## Conventions

- Scheme keys: `dmart_fifo`, `dmart_prio`, `reno`, `dctcp`, `d2tcp`,
  `pfabric`, `pq`, `sincronia`, `homa`, `xpass`, `ndp` (`lib/common.sh:scheme_args`).
- Run names: `l<load>_<scheme>[_warm<i>]` or `e<epoch>_<scheme>`; warm-up
  runs are excluded from plots.
- Per run: `logs/<name>.log` (full simulator output), `logs/<name>.json`
  (`scripts/parse_run.py` metrics), `traces/<name>/AITraces/` (price samples,
  coflow/flow-size traces), `logs/runs.jsonl` (command line, wall-clock).
- The market loop (`update_policies`) appends the average market price after
  every iteration to `logs/avg_price.txt` and its stdout to `logs/policy_updates.log`.
- Environment: `PYTHON` (needs numpy/scipy/matplotlib), `NS3_BUILD`,
  `DMART_JOBS` (max parallel simulations), `SINC_PRECOMP` (precomputed
  Sincronia orderings).

## Sincronia

Sincronia is emulated by replaying each pFabric run's coflow trace in
Sincronia's flow-level simulator (`ns-3-dev/sincronia/simulator/onlinesim`,
needs Gurobi) and feeding the resulting flow order to ns-3 as pFabric
priorities (`test_type 6`). Build it with
`make -C ns-3-dev/sincronia/simulator/onlinesim GUROBI_HOME=... GUROBI_VER=...`.
Without Gurobi the runners look for `sincronia_orders/<key>.csv` next to the
runner (orderings from our reference runs are shipped there) and otherwise
skip Sincronia with a warning.

## Reference runs

`reference_results/` (release asset) contains the `out/` directories of our own
runs of every runner on the machines described in the top-level `README.md`, so you can
re-plot without simulating: `python3 fig12/plot.py reference_results/fig12`.
