# DMart hardware prototype

DMart (FIFO) on an Intel Tofino switch with Linux senders: the code behind
Section 7 of the paper (Figures 16, 17 and 22). It needs a Tofino with SDE 9.6
and hosts with a BTF-enabled kernel, so it is not part of the reproducible
artifact claims. A recorded demo is linked from the top-level README.

```
src/switch/   dmart_data_plane.p4    the switch program: one second-price auction per egress
                                     port every ~205 us; bids read from the TCP option; winners
                                     to queue 4, losers to queue 0; price returned in datareq
              ports/pfcsetupmart.py  port bring-up (PTF), once per boot
              dumbbell_control_plane.py   control plane for Figs 16, 17 (two pairs, one bottleneck)
              star_control_plane.py       control plane for Fig 22 (eight hosts all-to-all)
              control_plane.py            the code behind both
              hosts.py                    MAC / switch port / IP of each host and the two host lists
src/host/     bid_sockops.bpf.c      eBPF sock_ops: writes the bid into every probe
              market_cc.bpf.c        eBPF struct_ops congestion control: follows the auction
              bid_loader.c           loads both programs and pins the maps (keep it running)
              bid_updater.c          swaps bidding tables at run time
              bid_logger.c           logs bids and prices to events.csv
              flow_gen.c             flow generator: Poisson arrivals, WebSearch sizes, objectives
              Makefile               builds everything above
src/scripts/  sweep.sh               Fig 16 sweep on one sender: all transports, all loads
              sweep_dl.sh            Fig 17 sweep, same protocol
              collect_and_plot.sh    pull both senders' runs and draw the figure
              testbed_hosts.py       sender names, receiver IPs, the eight star hosts (edit for your site)
              poisson_test.sh        one run: one load, one mode
              srpt_dl_test.py        Fig 17: half the flows get deadlines
              star_srpt_dl_test.py   Fig 22: eight servers, all-to-all
              srpt_experiment.py     trace generation and result collection
              plot_srpt_comparison.py, plot_srpt_dl_comparison.py, plot_star_srpt_dl_comparison.py
              refit_local.py         refits a sender's bidding tables after a warm-up run (used by the sweeps)
              bid_dp.py, plot_bid.py, build_bid_tables.py   fit bidding tables from recorded prices
              bid_tables/            the tables used for the paper's runs
              bid_run.sh, closed_loop_*.sh, setup_new_host.sh, testbed.conf
```

## Switch

Compile `src/switch/dmart_data_plane.p4` with your SDE's P4 build flow (we used SDE 9.6 and its cmake build) 
under the program name `dmart_data_plane`, load the kernel driver, and bring up the switch ports your hosts 
are plugged into at 50 Gbps. 
`src/switch/ports/pfcsetupmart.py` is the PTF script we use for the ports. Edit its two port lists for your cabling. 

###### Then run the switch data plane and control plane programs:

```
$SDE/run_switchd.sh -p dmart_data_plane                  # shell 1, keep it running
python3 src/switch/dumbbell_control_plane.py             # shell 2: Figs 16, 17 (star_control_plane.py for Fig 22)
```
###### Remember : Edit the hosts.py file to ensure correct MACs and IP addresses of your testbed hosts
The control plane fills the forwarding table from `src/switch/hosts.py` and installs the two entries that mark auction winners.
Without it the switch forwards nothing. The auction itself is entirely in the P4 program, which needs no change. 
`hosts.py` ships placeholders for hosts MACs and IP addresses. Put your MACs, switch ports and addresses in it.

## Hosts

The scripts know the senders, each sender's receiver and the eight star hosts from `src/scripts/testbed_hosts.py`. 
The hosts are labels, host1 to host8: host1 and host2 send, host3 and host4 receive, all eight form the star. 
Again, put your machine's hosts MACs and IP addresses in the `testbed_hosts.py` before running experiments.


###### On all hosts, load the bidding layer EBPF by running

```
make                                       # vmlinux.h from the running kernel, eBPF objects, tools
sudo ./bid_loader                          # terminal 1, stays in the foreground                  
```
###### On every receiver host, run

```
./flow_gen --server 5201 
````


## Experiments (to run on sender hosts)

Our topology: two senders (host1, host2), two receivers (host3, host4), one Tofino, both pairs sharing a 50 Gbps 
loopback cable between dev ports 172 and 140 as the bottleneck.

Each sweep runs every transport (DMart, Reno, CUBIC, DCTCP) at every load (30%, 50%, 70%) from one script. 
Flow sizes come from the WebSearch distribution scaled 10x (`--scale 10`), 1000 flows per sender.
We open 8 TCP connections per flow to saturate link bandwidth, with identical traces for every transport.

#### Bidding tables 
DMart warms up its bidding tables as in the simulations. At each load it first runs two warm-up rounds on other seeds.
After each round, every sender's bidding API refits its SRPT and deadline tables from the prices the switch reported. 
The next run then uses the refitted tables. Baselines run once per load, while DMart has additional 2 warmup runs to fill tables
A sweep takes about 12 minutes. `WARMUPS=0` skips the warm-up and `TABLES=<dir>` sets the starting tables.

From `src/scripts/` on each of the two senders. Both need the same START, an absolute Unix time.
Make it on one sender, paste the number on the other.

```
START=$(python3 -c 'import time; print(int(time.time())+20)'); echo $START   # sender 1
START=1797700000                                                              # sender 2: the number printed above
```

```
sudo DMART_HOST=host1 ./sweep.sh $START       # Fig 16: latency-sensitive flows only   (host2 on the other sender)
sudo DMART_HOST=host1 ./sweep_dl.sh $START    # Fig 17: half latency-sensitive, half deadline flows (slack 1 to 10 ms)
```

Then, from any machine that can ssh to both senders without a password:

```
./collect_and_plot.sh srpt      # pulls the Fig 16 runs from both senders, draws output/pdf/srpt_only_comparison.pdf
./collect_and_plot.sh srpt_dl   # same for Fig 17, output/pdf/srpt_dl_comparison.pdf
```

The collector reaches the senders at the addresses in `SSH_HOST` (or the labels
themselves) with your ssh user name, and expects this directory at the same
path under `$HOME` there. Environment overrides: `TESTBED_SSH_HOSTS`
("addr1 addr2"), `TESTBED_USER`, `TESTBED_REMOTE_DIR`.




## Debugging
If `bid_loader` stops with "the CC name is already registered", a previous
loader left `dmart_cc` registered in the kernel (it shows in
`/proc/sys/net/ipv4/tcp_available_congestion_control`). Remove it and start
the loader again:

```
sudo bpftool struct_ops list                        # the struct_ops map is called market_cc
sudo bpftool struct_ops unregister name market_cc   # or: unregister id <id>
sudo rm -rf /sys/fs/bpf/bid                         # stale pins from the old loader keep the map alive
```

If the kernel refuses because sockets still use it, close them (or reboot).
