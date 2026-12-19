# Original per-experiment drivers (as used for the paper)

These are the shell drivers that produced the paper's simulation results,
kept verbatim apart from path fixes so they run from anywhere
(`bash scripts/paper_drivers/<driver>.sh`). The artifact branch provides
cleaner, parallel, self-documenting runners under `experiments/`; prefer
those. Map:

| Driver | Simulator | Paper figure |
|---|---|---|
| `run_slo_test.sh` | testflow-ndp (`--slo_test=1`) | Fig 11 (explicit SLOs) |
| `run_convergence.sh` | homogennous_deadline_srpt_mix / testflow-ndp | Fig 14 (mixed objectives per load) |
| `run_drift.sh` + `workload_drift_trace.csv` | workloaddrift | Fig 15 (3-objective drift) |
| `run_flowtest.sh` | testflow (older) | early mixed-objective runs |
| `run_coflow_trace.sh` | coflow-trace + `fb_traces/` | Facebook-trace coflow replay (unused in the paper) |
| `run_full.sh`, `run_market.sh` + `run_full_*.csv` | testflow (older) | parameterised sweep driver; **its `bid_dp.py` calls use an older subcommand CLI and need updating before use** |

The Fig 10/20 driver (`run_drift.sh` variant with the 43-epoch trace) is
shipped with its records under `experiments/fig10_dynamics/paper_run/` on
the artifact branch. Each driver's market loop is: simulate, then `scripts/plot_bid.py` (price CDF),
then `scripts/bid_dp.py --mode default` (policy tables). The original Fig 15 run
used the older fitters `RL_deadline.py` / `RL_srpt.py` (removed; see git history
before the artifact release): `RL_srpt.py` is numerically identical to
`bid_dp.py`'s SRPT solver, but `RL_deadline.py` used a 0.1 win-keeps-slack
probability and a different terminal reward, so its deadline tables differ.
