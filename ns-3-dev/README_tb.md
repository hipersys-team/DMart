# Market TCP Testbed — README

A real-TCP implementation of the **Market Queue Discipline** from the ns-3
simulation.  Flows bid for bandwidth at each switch hop; winners get CWND=64
(line rate), losers get CWND=1 + throttled pacing (~3 MB/s).

---

## Table of Contents

1. [Architecture overview](#1-architecture-overview)
2. [File-by-file walkthrough](#2-file-by-file-walkthrough)
3. [Data-plane: P4 switch (pfc\_setup2.p4)](#3-data-plane-p4-switch)
4. [Kernel-space: eBPF programs](#4-kernel-space-ebpf-programs)
5. [User-space tools](#5-user-space-tools)
6. [Configuration](#6-configuration)
7. [Quick-start](#7-quick-start)
8. [How to read results](#8-how-to-read-results)
9. [Design notes and tradeoffs](#9-design-notes-and-tradeoffs)

---

## 1. Architecture Overview

```
┌────────────────────────────────────────────────────────────────────┐
│  Sender host                                                       │
│                                                                    │
│  flow_gen ──→  N data threads ─┐ all share flowid, n_threads=N    │
│           └──→  1 probe thread ┘ bid_tx_map registered per socket │
│                                                                    │
│  bid_sockops (sock_ops eBPF)                                       │
│    • Writes BID TCP option on every PSH segment (data + probe)     │
│    • Parses echoed ACK for WIN/LOSE feedback → updates pacing      │
│    • Probe socket: never throttled on LOSE (always sends 1/RTT)    │
│                                                                    │
│  market_cc (struct_ops TCP CC)                                     │
│    • Sets snd_cwnd = CWND_WIN(64) or CWND_LOSE(1) per socket       │
│    • Reads flow_state_map[flowid].agg_cwnd / n_threads            │
│                                                                    │
└────────────────────────────────┬───────────────────────────────────┘
                                 │ TCP with 12-byte BID option
                        ┌────────▼────────┐
                        │  P4 Switch      │
                        │  pfc_setup2.p4  │
                        │                 │
                        │  • Epoch timer  │
                        │  • curr_max[]   │ (probe only)
                        │  • reg_max[]    │ (winners list)
                        │  • reg_oversub  │ (winner slots)
                        │  • Grey-hop     │ (blockage avoidance)
                        └────────┬────────┘
                                 │ ACK with echoed BID option (WIN/LOSE bit)
                        ┌────────▼────────────────────────────────────────┐
                        │  Receiver host                                  │
                        │  flow_gen --server <port>                       │
                        │  (bid_sockops also loaded here; echoes option)  │
                        └─────────────────────────────────────────────────┘
```

### Per-flow thread model

Each logical flow creates:
- **N parallel data TCP sockets** (`--threads N`, default 8) — all open simultaneously,
  each sends `size/N` bytes; together they saturate a 100G NIC (single socket tops at ~25 Gbps)
- **1 probe TCP socket** — sends 1-byte probes every ~1 RTT

All N+1 sockets share the same **flowid**. The P4 switch treats them as one flow.
`market_cc` distributes `agg_cwnd / N` to each data socket.

### Probe packets

Probe packets carry the `AUC_FLAG_PROBE` bit in the BID option's `auctionflag`.
The P4 switch updates `curr_max[port]` **only** from probe packets, matching the
ns-3 design (one clean bid per RTT, not every data packet).

The probe socket sends 1-byte TCP data segments.  The receiver's `--server` mode reads
and discards them normally, so TCP ACKs the byte, `snd_una` advances, and there is no
sequence number accumulation.  A probe packet is ~75 bytes (Ethernet + IP + TCP 20 B +
BID option 12 B + 2 NOPs + 1 B payload), essentially the same size as a SYN or FIN.
Data accounting in `flow_gen` is unaffected because the probe socket is a separate TCP
connection — its bytes never count toward a flow's `size_bytes` progress.

---

## 2. File-by-file Walkthrough

```
testbed/
├── bid_common.h          # Shared constants, structs (BPF ↔ userspace)
├── bid_sockops.bpf.c     # sock_ops eBPF: option injection + WIN/LOSE parsing
├── market_cc.bpf.c       # struct_ops TCP CC: cwnd = WIN(64) or LOSE(1)
├── bid_loader.c          # Userspace: loads + pins eBPF programs and maps
├── bid_logger.c          # Userspace: ring-buffer consumer → bid_rcvd.log
├── bid_updater.c         # Userspace: manually update bid for a socket (debug)
├── flow_gen.c            # Traffic generator: Poisson/CDF, multi-thread, FCT
├── Makefile.ebpf         # Build system for all eBPF objects and tools
├── testbed.conf          # User-facing configuration (sourced by bid_run.sh)
├── bid_run.sh            # One-shot launcher: builds, loads BPF, runs flow_gen
└── pfc_setup2.p4         # P4 dataplane: auction, winner selection, grey-hop
```

---

## 3. Data-plane: P4 Switch (`pfc_setup2.p4`)

The P4 program implements the market auction entirely in the switch data plane.
No control-plane involvement is needed after the initial `reg_oversub` register write.

### Key registers (one entry per egress port)

| Register | Description |
|---|---|
| `reg_curr_max[port]` | Highest bid seen among **probe** packets this epoch |
| `reg_max[port]` | Winner snapshot from last epoch: `{bid, flowid}` |
| `reg_oversub[port]` | Number of winner slots (set once via bfrt/CLI; default 1) |
| `reg_epoch_ts[port]` | Timestamp of last epoch boundary |

### Auction flow per packet

```
Packet arrives with BID option
  └─ if (is_probe):
       curr_max update: if bid > reg_curr_max[port] → update
       (epoch boundary check via reg_epoch_ts)
         └─ at new epoch: reg_max ← reg_curr_max, reset reg_curr_max
  └─ Winner check (all packets):
       if flowid == reg_max[port].flowid → WIN bit set
       else                              → WIN bit cleared
  └─ Grey-hop check (upstream blockage avoidance):
       if curr_hop < grey_hop → packet not eligible for curr_max update
  └─ Queue assignment:
       probe:    qid=7  (highest priority, never dropped)
       WIN data: qid=4
       LOSE data: qid=0 (lowest priority)
```

### Setting oversubscription

```bash
# At switch CLI (Tofino bfrt_python):
bfrt.switch.SwitchIngress.reg_oversub.mod(port=<p>, f1=<slots>)
```

Default is 1 (one winner per port per epoch).  Set to 2 for 50G effective
bandwidth on a 100G port, etc.

---

## 4. Kernel-space: eBPF Programs

### 4.1 `bid_sockops.bpf.c` — BPF_PROG_TYPE_SOCK_OPS

Attached to cgroup v2 root.  Intercepts all TCP sockets on the host.

**`BPF_SOCK_OPS_HDR_OPT_LEN_CB`**: Reserve 12 bytes for the BID option on
outgoing data segments (PSH flag set or is_probe socket).

**`BPF_SOCK_OPS_WRITE_HDR_OPT_CB`**: Write the BID option:
- `bid`: current bid from `bid_tx_map[cookie]`
- `flowid`: from `bid_tx_map[cookie]`
- `auctionflag`: WIN/LOSE feedback from previous ACK + PROBE flag (if probe
  socket or once per RTT for data sockets, rate-limited via `probe_state_map`)
- `hop_data`: `{curr_hop, lose_hop}` from `grey_hop_map[cookie]`

**`BPF_SOCK_OPS_PARSE_HDR_OPT_CB`**: Parse the echoed BID option on incoming ACK:
- Extract `WIN` bit from switch-modified `auctionflag`
- Update `flow_state_map[flowid].agg_cwnd` (CWND_WIN=512 or CWND_LOSE=8)
- Update per-socket pacing rate:
  - WIN or is_probe → `PACING_WIN_PER_THREAD` (12.5 Gbps for 100G/8)
  - LOSE data → `PACING_LOSE_PER_THREAD` (3 MB/s, ~0.003% of 100G)
- Update `grey_hop_map[cookie].grey_hop` (lose_hop on LOSE, 0 on WIN)
- Emit `bid_event` to ring buffer for `bid_logger`

### 4.2 `market_cc.bpf.c` — BPF_STRUCT_OPS (TCP CC)

Registered as TCP congestion control named **`market_cc`**.  Flows opt in via:
```c
setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, "market_cc", 9);
```

**`market_ssthresh`**: Returns current `snd_cwnd` (no ssthresh halving).

**`market_cong_avoid`**: Called on every ACK.
- Reads `flow_state_map[flowid].agg_cwnd`
- Computes `per_socket_cwnd = agg_cwnd / n_threads`
- Sets `tp->snd_cwnd = per_socket_cwnd`

**`market_pkts_acked`**: Alias for `market_cong_avoid` (handles delayed ACKs).

---

## 5. User-space Tools

### 5.1 `bid_loader.c`

Loads and manages the eBPF programs for the duration of an experiment.
Run once as root before `flow_gen`.

```bash
sudo ./bid_loader &     # or: make -f Makefile.ebpf load
# ... run experiment ...
sudo pkill bid_loader   # unloads everything
```

**What it does:**
1. Loads `bid_sockops.bpf.o` and attaches it to the cgroup v2 root
2. Pins all maps under `/sys/fs/bpf/bid/maps/`
3. Loads `market_cc.bpf.o` and registers it as the `market_cc` TCP CC
4. Blocks until SIGTERM, then detaches and removes the pin directory

### 5.2 `flow_gen.c`

TCP traffic generator and receiver.

**Receiver** (run on the server host):
```bash
./flow_gen --server 5201
```
The server just accepts connections, receives data (discarding it), and echoes
the BID TCP option (bid_sockops handles this transparently).

**Sender** (primary Poisson mode):
```bash
./flow_gen --poisson 10.0.0.2 5201 \
           --cdf websearch_cdf.txt \
           --load 0.7 --link 100e9 --dur 30 \
           --threads 8 \
           --pct-srpt 80 --pct-deadline 20 \
           --dl-min 200 --dl-max 1000 \
           --log fct.csv
```

**Per-flow thread model:**
- Each flow spawns `--threads N` (default 8) data TCP connections + 1 probe connection
- All share the same flowid registered in `bid_tx_map`
- Data threads split `size_bytes` equally; last thread gets the remainder
- Thread 0 is the **bid master**: computes and publishes bid updates
- Threads 1..N-1 follow the bid master via `shared->current_bid`
- FCT = `max(all data thread completion times) - flow_start`
- Probe bytes are **never counted** toward the flow's data total

**Bid strategies:**
- `STRATEGY_SRPT`: `bid = MAX_BID / (1 + remaining_KB)` — decreasing with remaining
- `STRATEGY_DEADLINE`: initial bid `∝ (dl_max - slack) / range` (tighter = higher);
  dynamic update: bid ramps linearly to 999 as deadline approaches
- `STRATEGY_STATIC`: constant bid from `--bid` value

### 5.3 `bid_logger.c`

Consumes the BPF ring buffer emitted by `bid_sockops` and logs per-ACK events.
Default output is `bid_rcvd.log` in **append mode** so all flows, threads, and
experiment runs accumulate in one file.

```bash
./bid_logger &                    # append to bid_rcvd.log (default)
./bid_logger --out my.csv         # custom file, append mode
./bid_logger --overwrite          # overwrite bid_rcvd.log instead
./bid_logger --verbose            # also print to stdout
```

The `datareq` column is the **payment** the switch charges each winning flow.
Summing `datareq` over all ACKs for a `flowid` gives its total payment for the
experiment.  All threads of the same flow share the same `flowid`, so their
payments are naturally grouped in the log.

**CSV columns:**
```
ts_ns, cookie, bid, datareq, flowid, auctionflag, hop_data,
win, probe, grey_hop, curr_hop, lose_hop, rate_mbps
```

### 5.4 `bid_updater.c`

Debug tool to manually set a socket's bid at runtime.

```bash
./bid_updater --cookie <hex> --bid 800
```

### 5.5 `bid_run.sh`

One-shot launcher script.  Sources `testbed.conf`, builds all eBPF objects,
loads the BPF programs, attaches the TC egress filter, and runs `flow_gen`.
Tears down everything after `flow_gen` exits.

```bash
sudo ./bid_run.sh                 # uses testbed.conf
sudo ./bid_run.sh my_exp.conf     # custom config
sudo ./bid_run.sh --server-only   # load BPF only, start server manually
```

---

## 6. Configuration

Edit `testbed.conf` before running `bid_run.sh`.  All parameters can also be
overridden as environment variables.

### Network
```bash
SERVER_IP="10.0.0.2"    # receiver IP
SERVER_PORT=5201         # TCP port
```

### Traffic
```bash
CDF_FILE="websearch_cdf.txt"  # flow size distribution
LOAD=0.5                      # offered load (fraction of link rate)
LINK_GBPS=100                 # link speed for load computation
DURATION=30                   # experiment duration (seconds)
SEED=42                       # RNG seed
N_DATA_THREADS=8              # parallel data sockets per flow
```

### Flow strategy mix
```bash
PCT_SRPT=80       # % SRPT flows
PCT_DEADLINE=20   # % deadline flows (rest = static)
DL_MIN_US=200     # tightest deadline slack (µs)
DL_MAX_US=1000    # loosest deadline slack (µs)
STATIC_BID=500    # bid for static flows
```

### Output
```bash
OUT_CSV="fct.csv"   # per-flow FCT log (appended during experiment)
BW_CSV=""           # bandwidth time-series (disabled by default)
```

---

## 7. Quick-start

### Prerequisites (both hosts)
```bash
# Ubuntu 22.04 / kernel ≥ 5.13
apt install clang libbpf-dev iproute2 build-essential linux-tools-common

# Verify BTF support
ls /sys/kernel/btf/vmlinux   # must exist
```

### Receiver host
```bash
cd testbed/
make -f Makefile.ebpf
sudo ./bid_run.sh --server-only   # loads BPF, starts listening
./flow_gen --server 5201
```

### Sender host
```bash
cd testbed/
cp testbed.conf my_exp.conf
$EDITOR my_exp.conf              # set SERVER_IP, LOAD, N_DATA_THREADS, etc.
sudo ./bid_run.sh my_exp.conf
```

### Monitor payments live
In a separate terminal on the sender:
```bash
./bid_logger --verbose           # appends to bid_rcvd.log + prints to stdout
```

### After the experiment
```bash
cat fct.csv                      # per-flow FCT
cat bid_rcvd.log                 # per-ACK payment log (all threads/flows)
```

---

## 8. How to Read Results

### `fct.csv`
One row per logical flow (not per thread).

```
id, fid, size_bytes, fct_us, arrive_us, win_pkts, lose_pkts
```

- `id`: experiment-wide flow index (monotone)
- `fid`: flowid (0–127); shared across all N data threads
- `size_bytes`: total bytes the flow should transfer
- `fct_us`: flow completion time = max(thread done times) − flow start
- `arrive_us`: experiment-relative arrival time
- `win_pkts / lose_pkts`: aggregated across all data threads

Summary statistics (mean, p50, p95, p99, p999, min, max FCT) are printed to
stdout at the end of the experiment.

### `bid_rcvd.log`

One row per ACK on any socket (all flows, all threads, all experiments).

Key columns:
- `flowid`: links back to `fct.csv`; same flowid for all threads of one flow
- `datareq`: payment charged by switch this ACK — the "price" the flow paid
- `win`: 1 if this ACK confirms the flow won the auction
- `probe`: 1 if this ACK is for a probe packet

Aggregate payment per flow:
```bash
awk -F, 'NR>1 {payment[$5] += $4} END {for (f in payment) print f, payment[f]}' \
    bid_rcvd.log | sort -k1,1n
```

Average win rate per flow:
```bash
awk -F, 'NR>1 {win[$5]+=$8; tot[$5]++}
         END {for (f in tot) printf "fid=%d win=%.1f%%\n", f, 100*win[f]/tot[f]}' \
    bid_rcvd.log
```

---

## 9. Design Notes and Tradeoffs

### Probe-only curr_max update
The P4 switch updates `curr_max[port]` **only** from probe packets.  Data packets
are classified against the **previous** epoch's `reg_max` (winner snapshot).  This
prevents a single large winner from continuously refreshing its own `reg_max` entry
and starving new arrivals — matching the clean, round-based auction in the ns-3
simulation.

### Why separate probe socket?
A dedicated probe TCP connection ensures:
1. **Probe bytes are never counted as flow data** — the probe socket has its own
   `snd_una`/`snd_nxt`; `flow_gen` never charges them against `size_bytes`
2. **Probe pacing is independent** of data socket throttling — `bid_sockops` never
   throttles the probe socket on LOSE, so probes always reach the switch every RTT
3. **No TC BPF payload manipulation** — the probe socket sends 1-byte payloads that
   the receiver reads and ACKs normally; TCP sequence numbers advance cleanly with
   no retransmit accumulation.  The 1-byte payload adds ~1 B to a ~74 B header,
   so probe packets are effectively identical in size to SYN/FIN segments

### Grey-hop mechanism
When a flow loses at hop H, it sets `grey_hop = lose_hop` so that upstream
switches at hops 0..H-1 exclude it from `curr_max` updates.  This prevents
a flow that is blocked downstream from holding a winner slot at a non-bottleneck
hop.  The sender resets `grey_hop = 0` when it next wins.

### Multi-thread and n_threads
`market_cc` gives each data socket `agg_cwnd / n_threads` individual cwnd.
With `agg_cwnd = CWND_WIN = 512` and `n_threads = 8`:
- Each socket: cwnd = 64 MSS
- Each socket pacing: 12.5 Gbps
- Total: 8 × 12.5 = 100 Gbps (saturates 100G link)

With `agg_cwnd = CWND_LOSE = 8`:
- Each socket: cwnd = 1 MSS
- Each socket pacing: 3 MB/s
- Total: 8 × 3 = 24 MB/s (≈ 0.02% of 100G — effectively silent)

The probe socket registers separately with `n_threads = 1` and `is_probe = 1`.
It always runs at `PACING_WIN_PER_THREAD` regardless of auction outcome.

### Deadline bid ramp
Deadline flows start with a high initial bid if their slack is tight
(`bid = 999 × (dl_max − slack) / range + 1`) and ramp toward 999 as the
deadline approaches (`bid = 999 × elapsed / initial_slack + 1`).  Thread 0
is the bid master; it publishes the latest bid to `probe_shared->current_bid`
so the probe thread always carries the updated bid in its probes.
