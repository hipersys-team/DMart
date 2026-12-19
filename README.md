# DMart: a market for datacenter network objectives

DMart is a decentralized scheduling framework in which applications encode the
urgency and importance of their traffic as **bids**, and every switch port runs
a lightweight **second-price auction every RTT** to decide who sends. Latency,
deadline, coflow and minimum-bandwidth objectives (and new ones) coexist in one
fabric without per-objective queues or a central scheduler.

Paper: *Bring Your Own Objective: Inter-operability of Network Objectives in
Datacenters*, USENIX NSDI 2027. Artifact guide

```
git clone https://github.com/hipersys-team/DtMart.git && cd DtMart
pip3 install numpy scipy matplotlib
./getting_started.sh          # builds ns-3 and runs a 20-minute smoke test of Fig 12
```

## What is in this repository

| Directory | Content |
|---|---|
| [`ns-3-dev/`](ns-3-dev/) | ns-3 fork with DMart (switch auction queue discs, `TcpMarket` sender, bid TCP option, bidding-policy predictors) and ns-3 ports of Homa, NDP and ExpressPass next to pFabric, DCTCP, D2TCP and TCP-NewReno. Simulation scripts in `scratch/`. |
| [`ns-3-dev/scripts/`](ns-3-dev/scripts/) | the **bidding-policy toolkit**: price-CDF estimation (`plot_bid.py`), the dynamic programs that turn an objective and an entitlement into a bidding table (`bid_dp.py`), SLO inversion, Lipschitz-gated deployment, log parsing. See [`docs/BIDDING_POLICIES.md`](docs/BIDDING_POLICIES.md). |
| [`experiments/`](experiments/) | one runner and plotter per paper figure, with the paper's numbers for comparison and the raw records of the paper's drift experiments. See [`experiments/README.md`](experiments/README.md). |
| [`dmart_testbed/`](dmart_testbed/) | the hardware prototype: P4 program for Intel Tofino, eBPF `sock_ops` + `struct_ops` congestion control for Linux senders, flow generator, experiment tooling and a scripted [live demo](dmart_testbed/demo/README.md). |
| [`paper_data/`](paper_data/), [`docs/`](docs/) | plotted values of every evaluated figure; design, provenance and review notes. |

## Using DMart as a baseline

Three steps, all shown in `ns-3-dev/scratch/dmart-example.cc` and explained
in [`docs/USING_DMART.md`](docs/USING_DMART.md):

1. Install the market stack with `DmartHelper` (`ConfigureDefaults`,
   `InstallHosts`, `InstallQueues`): TcpMarket senders, an auction queue on
   every port, price recorders on the hosts.
2. Give every flow an `Objective` attribute (`Latency`, `Deadline`,
   `MinBandwidth`, `Coflow`, `BestEffort`); a DMart flow without one refuses
   to start. Deadlines and coflow ids are attributes too.
3. Keep the bidding policies fitted to your workload with
   `scripts/dmart_loop.py --sim <your program> --rounds N`, which runs the
   simulation, updates the price distribution and refits the tables, with
   `--refit never` for a frozen baseline and knobs for the adaptation speed
   and the entitlements.

The reference simulator used for the paper's figures is
`ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc` (144-host
leaf-spine, 50/200 Gbps; `--test_type` picks the scheme, `--sl --dl --cl --fl
--sh` the objective mix). To add an objective, see
[`docs/BIDDING_POLICIES.md`](docs/BIDDING_POLICIES.md#5-adding-a-new-objective).

## Requirements

Linux or macOS; g++ >= 9 / clang >= 12; cmake >= 3.13; Python 3.8-3.13 with
numpy, scipy, matplotlib. Gurobi is needed only to recompute Sincronia flow
orderings (precomputed ones are shipped). A `Dockerfile` is provided.

## License and citation

The ns-3 tree, including the DMart ns-3 code, is GPL-2.0-only (see
`ns-3-dev/LICENSE`). If you use DMart, please cite the NSDI '27 paper
(`CITATION.cff`).
