# DMart bidding policies: how they are fitted, stored and loaded

This is the "application side" of DMart: how a flow decides what to bid in
every per-link auction. Everything here lives in `ns-3-dev/scripts/` (offline
fitting, Python) and `ns-3-dev/src/internet/model/*-bid-predictor.cc` (online
table lookup, C++). If you want to use DMart as a baseline with your own
objective, this is the part you extend.

## 1. The loop

```
                 ns-3 run (TcpMarket flows bid from tables)
                      |   results/AITraces/maxbid-*.dat   (clearing prices seen by probes)
                      v
   scripts/plot_bid.py 0 1 --results <trace dir> --gamma 0.5
                      |   ewma_bid_cdf.txt  (global price CDF, EWMA across epochs)
                      v
   scripts/bid_dp.py --mode default --outdir src/internet/model
                      |   {dl,srpt,fair}_bid_strategy_0.csv  (one policy table per objective)
                      v
                 next ns-3 run
```

One iteration = one *epoch* in the paper. Static figures (12, 13, 14) run a
few warm-up iterations on shifted seeds and then measure; the drift figures
(10, 15, 20, 21) iterate once per epoch with the workload changing between
epochs. `experiments/lib/common.sh:update_policies` performs one iteration.

## 2. Price signature: `scripts/plot_bid.py`

```
python3 scripts/plot_bid.py IDD FF [--results DIR] [--gamma G] [--out ewma_bid_cdf.txt]
```

- `FF=1` reads every `DIR/AITraces/maxbid-*.dat` written by `BidRegistrar`
  (one line per probe ACK: `FID : <fid> MAXBID: <price>`), builds the empirical
  CDF of observed clearing prices on the grid 0..1500 (denominator N+1, so the
  top bid is never a certain win), and blends it into the existing file with
  `new = (1-G)*old + G*sample`. `G` defaults to 0.5 (0.75 was used for Fig 10).
- `FF=0` bootstraps a linear ramp (cold start, Appendix C.3).
- Output `ewma_bid_cdf.txt`: 1501 lines `bid,P(price <= bid)`, 6 decimals.
  Also writes `bid_cdf_<n>.txt` with the raw (un-smoothed) sample CDF.

## 3. Policy fitting: `scripts/bid_dp.py`

```
python3 scripts/bid_dp.py [--mode default|slo|group_slo] [--cdf ewma_bid_cdf.txt]
                          [--outdir src/internet/model] [--spec slo_targets.csv] [--workers N]
                          [--minbw-target 0.2] [--w-srpt 1.2] [--w-dl 0.75]
```

Units: time is measured in **slots of 10 us** (one auction round at 50 Gbps,
62,500 bytes). `PriceEnv` turns the CDF into the strict win probability
`F(b) = P(price < b)`, the expected payment `E[price | price < b]` and
`∫F`. Bids are in abstract market units (0..1500). The DP constants
(`BASE_REWARD = 120000`, `BASE_PENALTY = 300`, `DL_P = 0.95`, table sizes
201x201 and 501) are at the top of the file.

`--mode default` writes the three objective tables with the operator-chosen
entitlements `w_dl = 0.75` (deadline), `w_srpt = 1.2` (latency) and
`minbw = 0.20` (aim for 20 % of link rate so that the 10 % target of the
paper's bandwidth flows is met with margin; the paper-era `RL_fairness.py`
used the same 0.2, and aiming at exactly 0.10 leaves the 95th-percentile
bandwidth just under the target), i.e. the Pareto-knee operating point of
Fig 3:

| Objective (flow type) | Solver | State | Policy | Output |
|---|---|---|---|---|
| Deadline (2) | finite-horizon DP `deadline_solve` over remaining size X (0..200 slots) and slack Y (0..200 slots); a win reduces X and keeps slack w.p. `DL_P`; a loss consumes slack; terminal reward `R = 120000*w_dl` (+ up to 15 % early bonus) iff X=0 before Y=0 | (X, Y) | bid = marginal value of winning, `1 + V_win - V_lose`, capped at the max observed price | `dl_bid_strategy_<id>.csv`: 40401 rows `X,Y,bid` |
| Latency / SRPT (1) | closed-form renewal Bellman `srpt_solve`: per-slot stall penalty `c(s) = w_srpt*300*(1 - 0.9 s/500)` grows as the remaining size shrinks; bid = smallest b with `∫_0^b F >= c` | remaining slots s (0..500) | monotone in s | `srpt_bid_strategy_<id>.csv`: 501 rows `s,bid` |
| Min-bandwidth (0) | average-reward relative value iteration `minbw_solve`; state = EWMA link share r (step 0.001); win: `r' = 0.9r + 0.1`, loss: `r' = 0.9r`; reward `w*log(r'+0.001)`; `w` is inverted so the stationary share stays >= `minbw` | r in [0,1] | bid = argmax_b F(b)(v - E(b)) | `fair_bid_strategy_<id>.csv`: 1001 rows `r,bid` |
| Coflow (3) | no offline fit: `CoflowBidPredictor` (SEBF) bids the SRPT table value of the coflow's bottleneck size minus the flow's rank | runtime | | uses `srpt_bid_strategy_1.csv` / `dl_bid_strategy_0.csv` |
| Best effort (4) | constant bid 1 | | | |

`--mode slo` (Fig 11 and the SLO API of Section 4.2) reads
`scripts/slo_targets.csv`, one explicit SLO per row:

```
id,1,size_slots,target_slowdown            # latency SLO
id,2,size_slots,slack_slots,target_q       # deadline SLO: P(meet) >= target_q
id,3,size_slots,target_bandwidth           # min-bandwidth SLO (fraction of link)
```

and for each row bisects the smallest entitlement `w` whose policy meets the
target under the current price CDF (price-taking assumption), writing
`<type>_bid_strategy_<id>.csv`. `scripts/gen_slo_targets.py` draws a random
SLO population (counts, ranges and the "tight" fraction are constants at the
top of the file) and calls the inversion; `experiments/lib/common.sh:update_slo_policies`
wraps both. `scripts/lipschitz_monitor.py` optionally damps a freshly fitted
table towards the deployed one (Appendix C.1 stability condition).

## 4. How ns-3 uses the tables

- Every flow is created with an objective class (`m_flowtype`: 0 min-bw,
  1 latency, 2 deadline, 3 coflow, 4 best effort) and an SLO id (0 = the
  default table). `TcpSocketBase::SetFlowInit` loads
  `src/internet/model/<type>_bid_strategy_<slo>.csv` **relative to the process
  working directory**; a missing file is fatal. The experiment runners give
  each job its own `src/internet/model/` copy for that reason.
- On every ACK (`TcpMarket::PktsAcked`) and before every probe
  (`TcpSocketBase::SendProbePacket`) the predictor is queried with the
  remaining size in slots (and remaining slack / current share) and the bid
  is written into the `TcpOptionBid` option of the next probe.
- `EdfBidPredictor` additionally loads `src/internet/model/random_bidcdf.txt`
  in its constructor (legacy; kept because every TCP socket constructs one).

## 5. Adding a new objective

1. Write a solver in `bid_dp.py` that maps your state to a bid under
   `PriceEnv` (reward = your utility per Table 1 of the paper) and emit a CSV.
2. Add a predictor class in `src/internet/model/` (copy `srpt-bid-predictor.*`:
   `PopulateTables(path)` + `GetBestBid(state...)`), register it in
   `TcpSocketBase::SetFlowInit` under a new `m_flowtype`, and compute your
   state in `TcpMarket::PktsAcked` / `SendProbePacket`.
3. Assign the flow type in the simulation script (see how `sltype`, `dltype`,
   `fltype`, `cltype`, `bltype` are mapped in
   `scratch/market-simulator-fattree-testflow-ndp.cc`).

## 6. Files shipped as seeds

`experiments/seed_state/ewma_bid_cdf.txt` is the price CDF at the end of the
paper's SLO experiments; `experiments/seed_state/policies/` holds the default
tables fitted from it. Every runner starts from these so results do not
depend on a cold start. Delete `ewma_bid_cdf.txt` from a job directory and
run `plot_bid.py 0 0` to reproduce the cold-start experiment of Fig 18.
The complete set of 1657 per-SLO tables used for the paper is archived as a
release asset (`policy_tables_paper_snapshot.tgz`, 73 MB).
