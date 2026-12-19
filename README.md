# DMart artifact (NSDI '27, "Bring Your Own Objective")

#### This branch reproduces the simulation figures of the paper. 
#### DMart lets every flow bid for link time according to its objective (latency, deadline, coflow, minimum bandwidth, best effort)
#### Every switch port runs a second-price auction each RTT. 
#### The code is on the `main` branch. 
#### This branch adds the experiment runners, the paper's numbers and our reference results. 


## 1. Set up and check the build

- **System** — Linux or macOS, Git, Bash, Make and CMake 3.20+.
- **Compiler** — GCC 11+, Clang 17+ or AppleClang 15+.
- **Resources** — 4 cores and 4 GB RAM for the initial check. Allow 1–10 GB of disk space per full figure.

```bash
git clone -b artifact https://github.com/hipersys-team/DMart.git
cd DMart
```

Use Python 3.8–3.13. If `python3` points to 3.14, replace the first line below with `python3.11 -m venv .venv`.

```bash
python3 -m venv .venv
source .venv/bin/activate
python3 -m pip install numpy scipy matplotlib
./ns-3-dev/ns3 configure -d default
./getting_started.sh
```

**Allow about 30 minutes.** The script builds ns-3, runs a small DMart example, then compares seven schemes on 200 WebSearch flows at 50% load.

Look for `getting_started_out/fig12.pdf` and seven schemes in `getting_started_out/compare_to_paper.txt`. Each check replaces `getting_started_out/`.

### Sincronia for Figures 10, 13, 15 and 20

**No Gurobi installation is required for the default workloads.** The repository ships a Sincronia flow ordering for each load or epoch. ns-3 uses the ordering to assign packet priorities.

- If the Sincronia simulator builds, it computes a new ordering from each pFabric coflow trace.
- Otherwise, the script loads the matching CSV from `sincronia_orders/`. If the file is missing, it skips Sincronia and records a warning in `run.log`.

<details>
<summary><strong>Click here to recompute Sincronia flow orderings with Gurobi</strong></summary>

Install Gurobi with its C++ libraries and a valid license. Set the installation directory and library suffix for your system. This example uses Gurobi 11 on Linux.

```bash
export GUROBI_HOME=/opt/gurobi1101/linux64
export GUROBI_VER=110
export LD_LIBRARY_PATH="$GUROBI_HOME/lib:${LD_LIBRARY_PATH:-}"
make -C ns-3-dev/sincronia/simulator/onlinesim
```

Use a fresh output directory and check that `run.log` shows a completed Sincronia run for each load or epoch. The CSV lookup uses only the load or epoch, so a precomputed order may be wrong for a new seed or flow count.

</details>

## 2. Run a paper figure

From the repository root, enter [experiments/](experiments/) once.

```bash
cd experiments
```

Choose a command to run DMart and the baselines and generate the plots. Each script builds ns-3 if needed, runs every scheme, and writes `out/summary.csv`, the figure as `out/<fig>.pdf` and `out/compare_to_paper.txt` with your numbers next to the paper's. Click a figure number for the workload. Times assume 32 cores.

| Figure | Experiment | Run and plot | Full | Quick |
|:---:|---|---|---:|---:|
| [10, 20](#figures-10-and-20-changing-traffic-mix) | Four objectives under drift | `fig10.sh` | 1 day | 2 h |
| [11](#figure-11-meeting-explicit-slos) | SLO miss rate | `fig11.sh` | 2 h/seed | 25 min |
| [12](#figure-12-latency-only) | Flow completion time | `fig12.sh` | 5 h | 25 min |
| [13](#figure-13-coflows-only) | Coflow completion time | `fig13.sh` | 12–15 h | 1–1.5 h |
| [14](#figure-14-latency-and-deadlines) | Latency and deadlines | `fig14.sh` | 9 h/mix | 30 min |
| [15](#figure-15-workload-drift-with-coflows) | Three objectives under drift | `fig15.sh` | 6 h | 1.5 h |

**Try a short run first.** Add `--quick` for a smaller version of the actual simulation and give it a separate output directory to keep its measurements out of the full plot. Never point two runs at the same output directory: they share the price state and the fitted tables, and the second run would rewrite the first one's files.

```bash
fig12.sh --quick --out "$PWD/quick12"
```

**To check paper results, do the full run.** Each `run.sh` ends by drawing its figure: when it finishes it prints where the PDF, the per-run `summary.csv` and `compare_to_paper.txt` (this run next to the paper's values) are, all in the figure's `out/` folder, e.g. `fig12/out/fig12.pdf` for Figure 12. 

```bash
fig12.sh
```

To redraw a figure from saved results without simulating again: `python3 fig12/plot.py fig12/out`.



**Full runs take hours, so start them in `tmux` (or `screen`).** The run then survives a dropped ssh connection. Detach with `Ctrl-b d`, come back with `tmux attach -t fig12`.

```bash
tmux new -s fig12 -d 'fig12.sh > fig12.console 2>&1'
tail -f fig12/out/run.log      # progress, one line per finished run
```

Without tmux, `nohup fig12.sh > fig12.console 2>&1 &` does the same.

**Keep one figure per machine and cap the parallelism.** A runner starts up to one simulation per core for each of its scheme loops, so Fig 10 or Fig 14 with `--mix both` can put 50 to 80 simulations on one server. One simulation needs about 1 GB of memory for the 1000-flow runs (Figs 10, 11, 12, 15), 4 to 5 GB for the 7000-flow runs of Fig 14 and about 6 GB for the 500-coflow runs of Fig 13. Set `DMART_JOBS` so that jobs times that size fits in memory (16 on a 32-core, 256 GB server for Figs 13 and 14), and run the two Fig 14 mixes one after another or on two machines.

```bash
DMART_JOBS=16 fig14.sh --mix hetero
```

## 3. What each experiment runs

All runs use 144 hosts in nine racks, with 50 Gbps host links and 200 Gbps spine links. DMart updates its bidding tables during warm-up or between epochs. Plots exclude warm-ups.
Many simulations use multiple seeds to obtain stable results. 

### Figures 10 and 20. Changing traffic mix

##### Simulator: `ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc`.

- **Workload** — 43 epochs with varying load and traffic mix of latency, deadline, coflow, minimum-bandwidth and best-effort flows, with bursts and hotspots. DMart updates its bidding policies after each epoch.
- **Plots** — Figure 10 shows distributions of deadline misses, coflow and flow completion times, and shortfalls from a 10% bandwidth target. Figure 20 shows the same workload epoch by epoch.

### Figure 11. Meeting explicit SLOs

##### Simulator: `ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc`.

At 90% load, 150 flows have explicit service-level objectives (SLOs) for latency, deadlines or bandwidth. The other 850 form the background: short web RPCs in one panel; half short web RPCs and half best-effort storage flows in the other (a background of best-effort flows alone makes every scheme miss 2 to 5x more SLOs than in the paper's panel). Compare SLO miss rates against pFabric and Homa for each background.

For the **three-seed mean and range**, replace the single-seed command with the one below. It runs three warm-ups per background for seed 26 and reuses the resulting prices for seeds 27 and 28.

```bash
fig11/run_seeds.sh
```

### Figure 12. Latency only

##### Simulator: `ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc`.

Each run generates five bursts of 1,000 short WebSearch flows at loads from 40% to 90%. Check whether DMart’s mean flow completion time (FCT) stays within about 5% of pFabric and Homa, as reported in the paper.

### Figure 13. Coflows only

##### Simulator: `ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc`.

At 50%, 70% and 90% load, the script generates 500 coflows per run. Each coflow contains concurrent transfers between random host pairs, with sizes drawn uniformly from 100 KB to 6 MB. Compare mean coflow completion time (CCT) for DMart (FIFO), Sincronia, pFabric and DCTCP.

### Figure 14. Latency and deadlines

##### Simulators: `ns-3-dev/scratch/market-simulator-fattree-testflow-ndp.cc` for (a), `market-simulator-fattree-homogennous_deadline_srpt_mix.cc` for (b).

Each run measures deadline misses and normalized FCT with 7,000 flows at 50–90% load. Both panels run by default. Append a flag to select one.

- **(a) `--mix hetero`** — 90% short WebSearch flows and 10% LongFlow transfers with deadlines.
- **(b) `--mix homo`** — Sizes come from WebSearch, DataMining and Uniform with roughly equal probability. Each flow gets a deadline with 50% probability, independent of size.

### Figure 15. Workload drift with coflows

##### Simulator: `ns-3-dev/scratch/market-simulator-fattree-workloaddrift.cc`.

The traffic mix changes over 40 epochs with bursts and hotspots. The first panel tracks load, traffic mix and DMart’s market price. The other panels compare deadline misses, CCT and short-flow FCT across DMart (FIFO), pFabric and Sincronia.

### Other figures

- **16, 17 and 22** — Hardware results. The P4 program, the eBPF sender and the experiment and plotting scripts are in [`dmart_testbed/`](dmart_testbed/README.md)
Running them needs a Tofino testbed. 

## 4. Where things are

| | |
|---|---|
| Runners and shared code | [`experiments/`](experiments/) (`fig*/run.sh`, `fig*/plot.py`, `lib/`) |
| Values plotted in the paper | [`paper_data/`](paper_data/) |
| Our reference run | `reference_results` on the GitHub release; made with `experiments/collect_reference_results.sh` |
| Using DMart in your own simulation | [`docs/USING_DMART.md`](docs/USING_DMART.md), template `ns-3-dev/scratch/dmart-example.cc` |
| Bidding-policy toolkit | [`docs/BIDDING_POLICIES.md`](docs/BIDDING_POLICIES.md), `ns-3-dev/scripts/` |
| Hardware prototype | [`dmart_testbed/`](dmart_testbed/README.md) |
| Container | `docker build -t dmart-ae .` builds everything in Ubuntu 22.04 |

## 5. License and citation

GPL-2.0-only (see `ns-3-dev/LICENSE`). Please cite the NSDI '27 paper
(`CITATION.cff`).
