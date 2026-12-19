#!/usr/bin/env bash
# One-time host preparation (Ubuntu/Debian): build dependencies, DCTCP module, build.
#   sudo ./setup_new_host.sh
# Needs Linux >= 5.13 with BTF (CONFIG_DEBUG_INFO_BTF=y), see ../host/Makefile.
set -euo pipefail
cd "$(dirname "$0")"
[[ $EUID -eq 0 ]] || { echo 'Run with sudo' >&2; exit 1; }
apt-get update
apt-get install -y build-essential clang libbpf-dev libelf-dev zlib1g-dev "linux-tools-$(uname -r)" \
    python3-numpy python3-pandas python3-matplotlib tmux
modprobe tcp_dctcp
make -C ../host
printf '\nSetup complete. Start bid_loader (sudo ../host/bid_loader) and, on receivers, ../host/flow_gen --server 5201.\n'
