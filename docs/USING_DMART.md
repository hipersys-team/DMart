# Using DMart in your own ns-3 simulation

This page is for someone who wants DMart as a baseline, or as the system under
test, in a simulation they write themselves. There are three things to do.
Install the market stack. Tell each flow what it wants. Keep the bidding
policies fitted to your workload. A fourth section shows how to add an
objective of your own.

The complete, runnable version of everything below is
`ns-3-dev/scratch/dmart-example.cc`, about 150 lines.

```
cd ns-3-dev
./ns3 build
./ns3 run dmart-example                                        # 11 flows, 4 objectives, prints every FCT
python3 scripts/dmart_loop.py --sim dmart-example --rounds 3   # refit the policies and run again
```

## 1. Install the market stack with `DmartHelper`

```cpp
#include "ns3/dmart-helper.h"

DmartHelper dmart;
dmart.SetQueueType(DmartHelper::FIFO);     // DMart (FIFO). DmartHelper::PRIO gives DMart (Prio).
dmart.SetHostLinkRate(DataRate("50Gbps")); // rate of the host access links
dmart.ConfigureDefaults();                 // call this before creating any node or socket

// ... build your topology as usual (PointToPointHelper, InternetStackHelper) ...

dmart.InstallHosts(hosts);                 // price recorders on the hosts
dmart.InstallQueues(hostLinkDevices, 1);   // auction queue on every host port, 1 winner per auction
dmart.InstallQueues(uplinkDevices, k);     // and on every switch-to-switch port, k winners per auction
```

`ConfigureDefaults` makes `TcpMarket` the TCP of every socket. It also sets
the TCP parameters the paper's simulations use: 1436-byte segments, a 200 µs
minimum retransmit timeout, SACK on.

`InstallQueues` puts the market queue disc on the given devices. The second
argument is how many winners a port admits per RTT. Use 1 on a host link. On
an uplink use the ratio of the port rate to the host link rate. A 200 Gbps
uplink fed by 50 Gbps hosts admits 4.

Optional settings:

- `SetQueueSize("100p")`: queue limit of every market queue.
- `SetMinRto(MicroSeconds(200))`: minimum retransmit timeout.
- `SetRtoBackoff(false)`: for the non-DMart TCP variants in the same run,
  keep the retransmit timeout fixed instead of doubling it after each loss.
  DMart senders always keep it fixed.

## 2. Tell every flow what it wants

A DMart flow is an ordinary `BulkSendApplication` with one extra attribute,
`Objective`. A DMart sender that starts without an objective stops the
simulation with an error that says so. There is no silent default.

```cpp
BulkSendHelper src("ns3::TcpSocketFactory", InetSocketAddress(dstAddr, port));
src.SetAttribute("MaxBytes",  UintegerValue(500000));
src.SetAttribute("Objective", EnumValue(DMART_DEADLINE));
src.SetAttribute("Deadline",  DoubleValue(400));      // microseconds after the flow starts
src.Install(srcHost).Start(MicroSeconds(1020));
```

| Objective             | What the flow wants                              | Bids from                                   |
|-----------------------|--------------------------------------------------|---------------------------------------------|
| `DMART_LATENCY`       | finish as fast as possible                       | `srpt_bid_strategy_<id>.csv`                |
| `DMART_DEADLINE`      | finish before `Deadline`                         | `dl_bid_strategy_<id>.csv`                  |
| `DMART_MIN_BANDWIDTH` | keep at least a share of its link                | `fair_bid_strategy_<id>.csv`                |
| `DMART_COFLOW`        | finish together with the other flows of a coflow | `srpt_bid_strategy_1.csv`, `dl_bid_strategy_0.csv` |
| `DMART_BEST_EFFORT`   | nothing in particular                            | a constant low bid                          |

The other attributes are optional.

- `Deadline`: microseconds after the flow starts. Only deadline flows use it.
- `FlowId`: the id carried in the market header. Leave it at 0 and flows
  number themselves.
- `AppId`: the coflow id. Give all flows of one coflow the same `AppId`.
  They then share one coflow bidder, created before the first flow starts.
  All flows of a coflow must exist before `Simulator::Run()`. Left at 0,
  `AppId` equals `FlowId`.
- `SrcHost`, `DstHost`: host indices of a coflow flow, used to find the
  coflow's bottleneck.
- `SloId`: which table set to bid from, the `<id>` in the table above. 0 is
  the default set. `scripts/bid_dp.py --mode slo` writes one set per explicit
  SLO (see `docs/BIDDING_POLICIES.md`, section 4).
- `RegisterPrices`: record the clearing prices this flow sees. Default true.
  The next policy refit reads these records.
- `NumHops`: switch hops on the path. 2 within a rack, 4 across the spine.
  It sizes the sender's first burst.

Per-flow results come from the application's `FlowStats` trace. It fires once
when a flow completes with the flow id, deadline, FCT, size, hop count, app
id, measured bandwidth share, objective and SLO id. `dmart-example.cc` shows
the callback and how to connect it:

```cpp
Config::ConnectWithoutContext("/NodeList/*/ApplicationList/*/$ns3::BulkSendApplication/FlowStats",
                              MakeCallback(&FlowDone));
```

## 3. Keep the policies fitted with `scripts/dmart_loop.py`

A bidding table says what to bid in each flow state, given the distribution
of prices in the market. When your workload differs from the one the shipped
tables were fitted on, run the market loop. It simulates, updates the price
distribution from the recorded samples, refits the tables, and repeats. The
paper does this once per epoch. The figure runners in `experiments/` do it
between warm-up runs.

```
# the paper's protocol: refit after every round, 3 rounds
python3 scripts/dmart_loop.py --sim dmart-example --rounds 3

# frozen baseline: run once with the tables as they are
python3 scripts/dmart_loop.py --sim dmart-example --rounds 1 --refit never

# your own program and arguments, faster adaptation
python3 scripts/dmart_loop.py --sim my-sim --rounds 5 --gamma 0.75 -- --load=0.8
```

| Option | Meaning | Default |
|---|---|---|
| `--refit after-each` / `final` / `never` | when the tables are refitted | `after-each` |
| `--gamma G` | weight of the newest prices in the running price distribution | 0.5 |
| `--minbw-target X` | link share the min-bandwidth policy aims for | 0.2 |
| `--w-srpt`, `--w-dl` | how much latency and deadline flows are willing to pay | 1.2, 0.75 |
| `--seed-tables DIR` | start from known tables, e.g. `../experiments/seed_state/policies` | |
| `--tables DIR` | where the tables live. The simulators read `src/internet/model/` | `src/internet/model` |

Each round leaves `--out/round_N/` with the simulation's output, its price
samples and the tables it used. `--out/avg_price.txt` has the average
clearing price after every refit. When that number stops moving, the market
has settled for your workload. Three to six rounds is typical.

Your program only has to write the price samples. With `DmartHelper` that is
one call after `Simulator::Run()`:

```cpp
dmart.WritePriceSamples(hosts, "results");   // writes results/AITraces/maxbid-0.dat
```

## 4. Writing your own objective

An objective is a bidding policy: a rule that maps the flow's state to a bid.
DMart keeps it in a table, fitted offline from the price distribution and
looked up online by the sender. Adding one takes five steps. The latency
objective (`srpt`) is the simplest to copy.

**Step 1: decide the state and the utility.** The state is what the sender
knows about the flow, for example its remaining size in 10 µs slots. The
utility is what finishing is worth to the flow, as a function of the outcome.
Table 1 of the paper lists the utilities of the shipped objectives.

**Step 2: fit the table offline, in `scripts/bid_dp.py`.** Write a solver
that, for every state, finds the bid that maximises expected utility minus
expected payment under the price distribution `PriceEnv`. Copy `srpt_solve`
and `srpt_save` and rename them. Save the result as
`src/internet/model/<name>_bid_strategy_<id>.csv`, one `state,bid` line per
state. Call your solver from the `--mode default` branch of `main()`, next
to the three existing ones.

**Step 3: look the table up online, in `src/internet/model/`.** Copy
`srpt-bid-predictor.h` and `srpt-bid-predictor.cc` to
`<name>-bid-predictor.h` and `.cc`. Keep the two methods:
`PopulateTables(path)` reads your CSV, `GetBestBid(state)` returns the bid
for a state. Add both files to `src/internet/CMakeLists.txt` next to the
other predictors.

**Step 4: wire the sender.** Four small edits in `src/internet/model/`:

1. `tcp-socket-state.h`: add `Ptr<YourBidPredictor> m_your_bidder;` next to
   `m_srpt_bidder`.
2. `tcp-socket-base.cc`, constructor: create it next to the others,
   `m_tcb->m_your_bidder = CreateObject<YourBidPredictor>();`.
3. `tcp-socket-base.cc`, `SetFlowInit`: add a `case 5:` to the
   `switch (ftype)` that loads
   `src/internet/model/<name>_bid_strategy_<slo id>.csv` with
   `PopulateTables` and computes the first bid with `GetBestBid`. Copy the
   `case 1:` block.
4. `tcp-socket-base.cc`, the re-bid `switch (m_tcb->m_flowtype)` about
   2,500 lines earlier (search for `case 4:` followed by `mybid = 1`): add
   the same `case 5:` so the bid is refreshed on every probe.

Then give the objective a name: add `DMART_YOUR_NAME = 5` to the
`DmartObjective` enum in `src/applications/model/bulk-send-application.h`
and a `"YourName"` entry to the `Objective` attribute's `MakeEnumChecker`
list in `bulk-send-application.cc`. Raise the `ftype > 4` check in
`SetFlowInit` to `ftype > 5`.

**Step 5: use it.** Set `Objective` to your value in your simulation, add
your CSV name to the `TABLES` list at the top of `scripts/dmart_loop.py` so
the loop copies it per round, build, and run the loop for a few rounds. The
example is a good first test: give two of its flows your objective and
watch their FCTs.

Keep in mind: bids are integers from 1 to 1500, time is in 10 µs slots of
the host link, and a flow that bids 1 behaves like best effort.

## 5. Where things are

| | |
|---|---|
| Sender (bidding, probes, auction feedback) | `src/internet/model/tcp-market.cc`, `tcp-socket-base.cc` |
| Switch (per-link auction) | `src/internet/model/market-queue-disc-without-overcomm.cc` (FIFO), `market-queue-disc-with-priority.cc` (Prio) |
| Bidders (table lookup) | `src/internet/model/{srpt,edf,fair,coflow}-bid-predictor.cc` |
| Price recorder | `src/internet/model/bid-registrar.cc` |
| Policy fitting | `scripts/plot_bid.py` (price distribution), `scripts/bid_dp.py` (tables) |
| Stack helper, example, loop | `src/internet/helper/dmart-helper.cc`, `scratch/dmart-example.cc`, `scripts/dmart_loop.py` |
