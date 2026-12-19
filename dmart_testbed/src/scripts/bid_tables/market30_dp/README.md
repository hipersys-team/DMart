# Policies fitted to recorded 30% market feedback

Source: both senders in the saved 2,000-flow, WebSearch 10x, seed-1 market 30% run. 155,039 probe feedback samples; datareq is the observed switch price, not the locally submitted bid. See price_model.json for source hashes/counts and sampling assumptions.

From experiment/:

```sh
python3 ../plot_bid.py --events results/market_*load30*/host1/events.csv results/market_*load30*/host2/events.csv --out bid_tables/market30_dp --show
python3 ../bid_dp.py --cdf bid_tables/market30_dp/price_cdf.csv --out bid_tables/market30_dp --show
```

SRPT solves the discrete renewal Bellman objective using the empirical CDF. Same size-shaped waiting penalty family as scripts/bid_dp.py; exact discrete expected-cost minimization replaces the integral approximation. Default penalty=300*1.2*(1-0.9*state/5999). Objective value is a chosen parameter, not learned from feedback. --srpt-w and --epsilon expose it. The table contains 1,973 distinct bids, range 3698..5727, rather than reproducing the old formula. No identical-performance claim is made.

State for deployed SRPT: floor(total remaining unacknowledged bytes / 65536), last row clamped. No hot-path disk reads. Current loader supports this monotone 2-column SRPT table.

Deadline CSV is (remaining service slots, EXTRA slack slots, bid), using the original ns-3 DL_P=0.95 recursion and a 72 us quantum (450000 bytes of service at 50 Gbps). The runtime loads it with --deadline-table. Deadline is fixed at scheduled arrival + serialization time + sampled extra slack; elapsed setup and transmission time consume that allowance. Each lookup divides BOTH remaining service time and remaining time until deadline by 72 us, floors each with minimum 1, then uses their difference as the slack index. Infeasible states bid 1, as in edf-bid-predictor.cc. Remaining service tracks bytes transmitted, across all eight sockets, without waiting for data ACKs.

A trace can append a sixth column, extra slack in microseconds: positive selects deadline bidding; zero/absent retains SRPT. Pass --deadline-table bid_tables/market30_dp/dl_bid_strategy_0.csv to srpt_experiment.py run. Existing Poisson SRPT traces are not converted into deadline flows merely by loading a table. Automated 50/50 trace assignment and mixed-objective reporting are a separate next step.

Strict ties are treated as losses; no fake sample or bootstrap distribution is added. This is an empirical, policy-conditioned stationary-price approximation, not an equilibrium or attainment guarantee. Feedback logging, stale/self prices and multi-link effects can bias this model. Raw files and all assumptions are preserved. Caps and infeasible states are explicit.

Run the learned SRPT table on each sender from experiment/:

```sh
sudo ./poisson_test.sh 1000 "$START" --load 0.3 --distribution websearch --scale 10 --seed 1 --threads 8 --mode dmart --srpt-table bid_tables/market30_dp/srpt_bid_strategy_0.csv --out runs/srpt-dp-load30
```
