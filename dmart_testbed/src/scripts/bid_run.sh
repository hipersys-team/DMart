#!/usr/bin/env bash
# bid_run.sh  –  End-to-end launcher for Market TCP testbed (sender host).
#
# Usage:
#   sudo ./bid_run.sh [testbed.conf]
#
# If a config file path is given it overrides the default testbed.conf.
# All parameters can also be overridden as environment variables.
#
# Receiver host setup:
#   1.  sudo ./bid_run.sh --server-only   (loads eBPF only; no flow_gen)
#   2.  ../host/flow_gen --server <SERVER_PORT>
#
# How FCT results work:
#   • Per-flow FCT is appended to OUT_CSV as each flow completes.
#   • Summary statistics (mean, p50, p95, p99, p999) are printed to stdout
#     at the end of the experiment and also written to stdout when g_stop fires.
#   • Live per-packet events can be streamed during the run with:
#       ../host/bid_logger --out events.csv

set -euo pipefail

RED='\033[0;31m'; GRN='\033[0;32m'; YEL='\033[1;33m'; NC='\033[0m'
info()  { echo -e "${GRN}[info]${NC}  $*"; }
warn()  { echo -e "${YEL}[warn]${NC}  $*"; }
die()   { echo -e "${RED}[error]${NC} $*" >&2; exit 1; }

# ── 1. Load config ────────────────────────────────────────────────────────────
CONF="${1:-testbed.conf}"
if [[ -f "$CONF" ]]; then
    info "Loading config from $CONF"
    # shellcheck source=/dev/null
    source "$CONF"
else
    warn "Config file $CONF not found; using defaults / environment variables."
fi

# Apply defaults for anything not set by the config.
SERVER_IP="${SERVER_IP:-10.0.0.2}"
SERVER_PORT="${SERVER_PORT:-5201}"
CDF_FILE="${CDF_FILE:-websearch_cdf.txt}"
LOAD="${LOAD:-0.5}"
LINK_GBPS="${LINK_GBPS:-100}"
DURATION="${DURATION:-30}"
SEED="${SEED:-42}"
OUT_CSV="${OUT_CSV:-fct.csv}"
BW_CSV="${BW_CSV:-}"
BW_INTERVAL_US="${BW_INTERVAL_US:-10000}"
PCT_SRPT="${PCT_SRPT:-100}"
PCT_DEADLINE="${PCT_DEADLINE:-0}"
N_DATA_THREADS="${N_DATA_THREADS:-8}"
DL_MIN_US="${DL_MIN_US:-200}"
DL_MAX_US="${DL_MAX_US:-1000}"
STATIC_BID="${STATIC_BID:-500}"
CGROUP_ROOT="${CGROUP_ROOT:-/sys/fs/cgroup}"
BPF_PIN_DIR="${BPF_PIN_DIR:-/sys/fs/bpf/bid}"

# ── 2. Kernel & tool checks ───────────────────────────────────────────────────
info "Checking kernel version..."
KVER=$(uname -r)
KMAJ=$(echo "$KVER" | cut -d. -f1)
KMIN=$(echo "$KVER" | cut -d. -f2)
if [ "$KMAJ" -lt 5 ] || { [ "$KMAJ" -eq 5 ] && [ "$KMIN" -lt 13 ]; }; then
    die "Kernel $KVER is too old.  Need >= 5.13 for struct_ops TCP CC."
fi
info "Kernel $KVER — OK"

for tool in clang gcc bpftool; do
    command -v "$tool" &>/dev/null || die "$tool not found. Run: apt install clang linux-tools-generic build-essential"
done
[ -f /usr/include/bpf/bpf.h ] || die "libbpf-dev not found. Run: apt install libbpf-dev"
# bid_loader needs libbpf >= 0.7; if the build fails, install a newer libbpf.
# Quick check: the 0.7 API symbol bpf_map__attach_struct_ops must be present.
if ! nm -D /usr/lib/$(uname -m)-linux-gnu/libbpf.so.* 2>/dev/null \
        | grep -q bpf_map__attach_struct_ops; then
    warn "libbpf < 0.7 detected – bid_loader may fail to compile."
    warn "Upgrade: git clone -b v1.3.0 https://github.com/libbpf/libbpf && cd libbpf/src && make && sudo make install prefix=/usr && sudo ldconfig"
fi

# ── 3. Build ──────────────────────────────────────────────────────────────────
info "Building eBPF objects and tools..."
make -C ../host

# ── 4. Mount BPF filesystem ───────────────────────────────────────────────────
if ! mountpoint -q /sys/fs/bpf; then
    info "Mounting BPF filesystem..."
    mount -t bpf bpf /sys/fs/bpf
fi
mkdir -p "$BPF_PIN_DIR/maps"

# ── 5. Load both BPF programs via bid_loader ─────────────────────────────────
# bid_loader uses the libbpf C API directly:
#   • Forces SOCK_OPS type → avoids "failed to guess … sock_ops/" bpftool errors
#   • Shares maps between bid_sockops and market_cc via bpf_map__reuse_fd()
#   • Registers market_cc as TCP CC via bpf_map__attach_struct_ops()
#   • Runs in background, blocks until killed, cleans up on exit
#
# Requires libbpf >= 0.7.  If bid_loader fails to compile, see its header.

info "Starting bid_loader (loads eBPF + registers market_cc TCP CC)..."
../host/bid_loader \
    --cgroup  "$CGROUP_ROOT" \
    --pin-dir "$BPF_PIN_DIR" &
LOADER_PID=$!

# Wait up to 15 s for maps to appear (bid_loader pins them before blocking)
info "Waiting for BPF maps to be pinned..."
for i in $(seq 1 15); do
    [ -e "$BPF_PIN_DIR/maps/bid_event_rb" ] && break
    sleep 1
done
if ! [ -e "$BPF_PIN_DIR/maps/bid_event_rb" ]; then
    kill "$LOADER_PID" 2>/dev/null || true
    die "bid_loader did not pin maps after 15 s. Check: dmesg | tail -30"
fi
info "BPF programs loaded and market_cc registered (loader PID=${LOADER_PID})."

# ── 8. Server-only mode ───────────────────────────────────────────────────────
if [[ "${1:-}" == "--server-only" ]]; then
    info "Server-only mode: eBPF loaded.  Start receiver with:"
    info "  ../host/flow_gen --server $SERVER_PORT"
    exit 0
fi

# ── 10. Build flow_gen arguments ──────────────────────────────────────────────
FLOW_GEN_ARGS=(
    --poisson "$SERVER_IP" "$SERVER_PORT"
    --cdf     "$CDF_FILE"
    --load    "$LOAD"
    --link    "${LINK_GBPS}e9"
    --dur     "$DURATION"
    --seed    "$SEED"
    --log     "$OUT_CSV"
    --threads      "$N_DATA_THREADS"
    --pct-srpt     "$PCT_SRPT"
    --pct-deadline "$PCT_DEADLINE"
    --dl-min       "$DL_MIN_US"
    --dl-max       "$DL_MAX_US"
    --bid          "$STATIC_BID"
)

if [[ -n "$BW_CSV" ]]; then
    FLOW_GEN_ARGS+=(--bwlog "$BW_CSV" --bwint "$BW_INTERVAL_US")
fi

# ── 11. Run flow generator ────────────────────────────────────────────────────
info "Starting flow_gen → $SERVER_IP:$SERVER_PORT"
info "  load=$LOAD  dur=${DURATION}s  srpt=${PCT_SRPT}%  deadline=${PCT_DEADLINE}%"
info "  FCT results → $OUT_CSV"
echo ""

../host/flow_gen "${FLOW_GEN_ARGS[@]}"

# ── 12. Tear down ─────────────────────────────────────────────────────────────
info "Stopping bid_loader (detaches sockops + unregisters market_cc)..."
kill "$LOADER_PID" 2>/dev/null || true
wait "$LOADER_PID" 2>/dev/null || true

info "Done.  FCT results in $OUT_CSV"
