# Makefile  –  Build the DMart eBPF sender, loader, logger and flow generator
#
# Usage (from src/host/):
#   make           # build all (generates vmlinux.h from the running kernel first)
#   make clean     # remove build artefacts
#
# Requirements:
#   clang >= 12       (BPF target, BTF support)
#   libbpf-dev        (apt install libbpf-dev  /  dnf install libbpf-devel)
#   Linux >= 5.13     (BPF_SOCK_OPS_*_HDR_OPT_* + TCP_BPF_SNDCWND_CLAMP
#                      + struct_ops TCP CC support)

CC        := gcc
CLANG     := clang

# BPF programs use vmlinux.h (generated from running kernel BTF) instead of
# system linux-headers so they are not sensitive to the distro header version.
# vmlinux.h is generated once per host with: bpftool btf dump file /sys/kernel/btf/vmlinux format c
# The -I. flag makes both vmlinux.h and bid_common.h findable.
# libbpf headers (<bpf/bpf_helpers.h> etc.) come from libbpf-dev at /usr/include/bpf/.

BPF_CFLAGS := \
    -O2 -g -Wall \
    -target bpf \
    -D__BPF_TRACING__ \
    -I.

CFLAGS     := -O2 -g -Wall
LDFLAGS    := -lbpf

.PHONY: all clean load unload

all: vmlinux.h bid_sockops.bpf.o market_cc.bpf.o bid_loader bid_updater flow_gen bid_logger
	@echo "Build complete."

# ── vmlinux.h: generated from the running kernel's BTF ───────────────────
# Requires: bpftool (apt install linux-tools-$(uname -r))
# Requires: CONFIG_DEBUG_INFO_BTF=y  (standard on Ubuntu ≥ 20.04, Debian ≥ 11)
# Safe to commit; re-generate whenever you upgrade the kernel.
vmlinux.h:
	@echo "Generating vmlinux.h from running kernel BTF..."
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@
	@echo "Generated vmlinux.h"

# ── BPF sock_ops program: option injection, WIN/LOSE parsing ─────────────
bid_sockops.bpf.o: bid_sockops.bpf.c bid_common.h vmlinux.h
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@
	@echo "Built $@"

# ── BPF struct_ops TCP CC: owns cwnd, sets it to WIN(64) or LOSE(1) ──────
# Shares bid_result_map with bid_sockops (loader wires the fd at load time).
market_cc.bpf.o: market_cc.bpf.c bid_common.h vmlinux.h
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@
	@echo "Built $@"

# ── Userspace loader (run once as root; pins maps, keeps programs attached) ─
# bid_loader.c loads bid_sockops.bpf.o + market_cc.bpf.o via libbpf, pins all
# maps under /sys/fs/bpf/bid/, attaches sock_ops to the cgroup root, and
# registers market_cc as a TCP CC struct_ops object.  It then blocks until
# SIGTERM/SIGINT, at which point it detaches and removes the pin directory.
bid_loader: bid_loader.c bid_common.h
	$(CC) $(CFLAGS) $< $(LDFLAGS) -o $@
	@echo "Built $@"

# ── Userspace bid updater (standalone, run per sender socket) ─────────────
bid_updater: bid_updater.c bid_common.h
	$(CC) $(CFLAGS) $< $(LDFLAGS) -o $@
	@echo "Built $@"

# ── TCP flow generator with integrated BID map support ───────────────────
# -lm needed for log() used in Poisson inter-arrival time sampling
flow_gen: flow_gen.c bid_common.h flow_timing.h data_debug.h probe_debug.h deadline_table.h srpt_table.h
	$(CC) $(CFLAGS) $< $(LDFLAGS) -lpthread -lm -o $@
	@echo "Built $@"

# ── Per-ACK ring buffer logger: reads bid_event_rb → CSV ─────────────────
# bid_logger.c consumes the BPF ring buffer pinned at
# /sys/fs/bpf/bid/maps/bid_event_rb and writes one CSV row per ACK event
# to stdout or a log file.  Useful for per-packet analysis.
bid_logger: bid_logger.c bid_common.h
	$(CC) $(CFLAGS) $< $(LDFLAGS) -o $@
	@echo "Built $@"

# ── Convenience targets ───────────────────────────────────────────────────

# Load and attach in the background (detaches on Ctrl-C or kill)
load: bid_loader market_cc.bpf.o bid_sockops.bpf.o
	sudo ./bid_loader &
	@echo "bid_loader started (bid_sockops + market_cc).  Maps at /sys/fs/bpf/bid/"

# Detach by killing the loader (also un-registers market_cc TCP CC)
unload:
	sudo pkill -f bid_loader || true
	@echo "bid_loader stopped."

clean:
	rm -f vmlinux.h bid_sockops.bpf.o market_cc.bpf.o \
	      bid_loader bid_updater flow_gen bid_logger
	@echo "Clean."
