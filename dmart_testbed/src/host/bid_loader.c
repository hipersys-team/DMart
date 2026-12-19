// SPDX-License-Identifier: GPL-2.0
//
// bid_loader.c  –  Load and attach Market TCP BPF programs via libbpf API.
//
// Requires: libbpf >= 0.7.0  (for bpf_map__attach_struct_ops + bpf_link__pin)
//
//   Ubuntu 22.04 ships libbpf 0.5.0 which is too old.  Upgrade with:
//     sudo apt-get install linux-tools-$(uname -r) linux-tools-generic
//   If that does not provide headers, build from source:
//     git clone --depth 1 -b v1.3.0 https://github.com/libbpf/libbpf.git
//     cd libbpf/src && make && sudo make install prefix=/usr && sudo ldconfig
//
// Usage (as root):
//   ./bid_loader [--cgroup <path>] [--pin-dir <path>]
//               [--sockops <bid_sockops.bpf.o>]
//               [--cc      <market_cc.bpf.o>]
//
// Defaults:
//   cgroup  = /sys/fs/cgroup
//   pin-dir = /sys/fs/bpf/bid
//   sockops = ./bid_sockops.bpf.o
//   cc      = ./market_cc.bpf.o
//
// What it does:
//   1. Opens bid_sockops.bpf.o and forces BPF_PROG_TYPE_SOCK_OPS on every
//      program, bypassing the section-name-guessing that causes bpftool to
//      fail on some libbpf versions ("failed to guess … 'sock_ops/'").
//   2. Loads bid_sockops into the kernel, pins every map under
//      <pin-dir>/maps/ and pins the program itself under <pin-dir>/bid_sockops.
//   3. Attaches bid_sockops to the cgroup root as BPF_CGROUP_SOCK_OPS.
//   4. Opens market_cc.bpf.o and REUSES the already-loaded maps from step 2
//      via bpf_map__reuse_fd(), so both programs share the same live tables.
//   5. Loads market_cc into the kernel.
//   6. Registers market_cc as TCP congestion control "market_cc" via
//      bpf_map__attach_struct_ops() and pins the resulting BPF link under
//      <pin-dir>/market_cc.
//   7. Blocks until SIGTERM/SIGINT, then detaches, unregisters, and removes
//      the pin directory.

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include "bid_common.h"

// ── Compile-time version guard ────────────────────────────────────────────
// bpf_map__attach_struct_ops was introduced in libbpf 0.7.0.
// If your build fails here with "implicit declaration / undefined reference",
// upgrade libbpf (see header comments above).
#ifdef LIBBPF_MAJOR_VERSION
#  if LIBBPF_MAJOR_VERSION == 0 && LIBBPF_MINOR_VERSION < 7
#    error "libbpf >= 0.7.0 required.  See header comments in bid_loader.c."
#  endif
#endif

// ── Defaults ──────────────────────────────────────────────────────────────
#define DEFAULT_CGROUP    "/sys/fs/cgroup"
#define DEFAULT_PIN_DIR   "/sys/fs/bpf/bid"
#define DEFAULT_SOCKOPS   "./bid_sockops.bpf.o"
#define DEFAULT_CC        "./market_cc.bpf.o"

// ── Signal ────────────────────────────────────────────────────────────────
static volatile int g_stop = 0;
static void on_signal(int s) { (void)s; g_stop = 1; }

// ── libbpf logging: suppress debug noise ─────────────────────────────────
static int libbpf_log(enum libbpf_print_level lvl,
                      const char *fmt, va_list ap)
{
    if (lvl == LIBBPF_DEBUG) return 0;
    return vfprintf(stderr, fmt, ap);
}

// ── Helpers ───────────────────────────────────────────────────────────────
static void mkdir_p(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

#define die(fmt, ...) \
    do { fprintf(stderr, "[error] " fmt "\n", ##__VA_ARGS__); exit(1); } while(0)
#define info(fmt, ...) printf("[info]  " fmt "\n", ##__VA_ARGS__)
#define warn(fmt, ...) fprintf(stderr, "[warn]  " fmt "\n", ##__VA_ARGS__)

// ── Main ──────────────────────────────────────────────────────────────────
int main(int argc, char **argv)
{
    const char *opt_cgroup  = DEFAULT_CGROUP;
    const char *opt_pin_dir = DEFAULT_PIN_DIR;
    const char *opt_sockops = DEFAULT_SOCKOPS;
    const char *opt_cc      = DEFAULT_CC;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cgroup")  && i+1 < argc) opt_cgroup  = argv[++i];
        if (!strcmp(argv[i], "--pin-dir") && i+1 < argc) opt_pin_dir = argv[++i];
        if (!strcmp(argv[i], "--sockops") && i+1 < argc) opt_sockops = argv[++i];
        if (!strcmp(argv[i], "--cc")      && i+1 < argc) opt_cc      = argv[++i];
    }

    libbpf_set_print(libbpf_log);

    if (access("/sys/fs/bpf", F_OK) != 0)
        die("BPF filesystem not mounted at /sys/fs/bpf. "
            "Run: mount -t bpf bpf /sys/fs/bpf");

    char maps_dir[512];
    snprintf(maps_dir, sizeof(maps_dir), "%s/maps", opt_pin_dir);
    mkdir_p(maps_dir);

    char sockops_pin[512], cc_pin[512];
    snprintf(sockops_pin, sizeof(sockops_pin), "%s/bid_sockops", opt_pin_dir);
    snprintf(cc_pin,      sizeof(cc_pin),      "%s/market_cc",   opt_pin_dir);

    // ── Stale-cleanup ─────────────────────────────────────────────────────
    // If a previous bid_loader crashed or was SIGKILL'd without running its
    // atexit cleanup, the market_cc struct_ops TCP CC may still be registered
    // in the kernel (held alive by the pinned link file).  Open the stale pin
    // and call bpf_link_detach() to force-unregister before we try to
    // re-register with the same name (which would fail with EEXIST).
    {
        int stale = bpf_obj_get(cc_pin);
        if (stale >= 0) {
            info("Detaching stale market_cc link at %s ...", cc_pin);
            bpf_link_detach(stale);
            close(stale);
        }
    }
    // Detach any stale sockops from the cgroup (idempotent).
    {
        int cg = open(opt_cgroup, O_RDONLY | O_DIRECTORY);
        if (cg >= 0) {
            bpf_prog_detach(cg, BPF_CGROUP_SOCK_OPS);   /* ignore error */
            close(cg);
        }
    }
    // Remove stale pin dir so no leftover map pins interfere.
    {
        char rmcmd[600];
        snprintf(rmcmd, sizeof(rmcmd), "rm -rf '%s'", opt_pin_dir);
        (void)system(rmcmd);
        mkdir_p(maps_dir);
    }

    // ── 1. Load bid_sockops ───────────────────────────────────────────────
    info("Opening %s ...", opt_sockops);
    struct bpf_object *sk_obj = bpf_object__open(opt_sockops);
    if (!sk_obj)
        die("bpf_object__open(%s): %s", opt_sockops, strerror(errno));

    // Explicitly set SOCK_OPS type on every program so libbpf does not rely
    // on the ELF section name (which differs between libbpf versions:
    // old = "sock_ops/funcname", new = "sockops").
    struct bpf_program *prog;
    bpf_object__for_each_program(prog, sk_obj)
        bpf_program__set_type(prog, BPF_PROG_TYPE_SOCK_OPS);

    info("Loading %s into kernel ...", opt_sockops);
    if (bpf_object__load(sk_obj) < 0)
        die("bpf_object__load(%s): %s  "
            "(check 'dmesg | tail -20' for verifier errors)",
            opt_sockops, strerror(errno));

    // Pin every map under <pin-dir>/maps/<map_name>
    struct bpf_map *map;
    bpf_object__for_each_map(map, sk_obj) {
        char pin[512];
        snprintf(pin, sizeof(pin), "%s/%s", maps_dir, bpf_map__name(map));
        if (bpf_map__pin(map, pin) < 0)
            warn("pin map %s → %s: %s",
                 bpf_map__name(map), pin, strerror(errno));
        else
            info("  pinned  %-28s → %s", bpf_map__name(map), pin);
    }

    // Pin the program itself (optional, for bpftool inspection)
    struct bpf_program *sk_prog =
        bpf_object__find_program_by_name(sk_obj, "bid_sock_ops");
    if (!sk_prog)
        die("'bid_sock_ops' program not found in %s", opt_sockops);

    if (bpf_program__pin(sk_prog, sockops_pin) < 0)
        warn("pin bid_sock_ops prog → %s: %s", sockops_pin, strerror(errno));

    // Attach to cgroup root
    int cg_fd = open(opt_cgroup, O_RDONLY | O_DIRECTORY);
    if (cg_fd < 0)
        die("open cgroup %s: %s", opt_cgroup, strerror(errno));

    int sk_fd = bpf_program__fd(sk_prog);
    if (bpf_prog_attach(sk_fd, cg_fd, BPF_CGROUP_SOCK_OPS, 0) < 0)
        die("bpf_prog_attach(SOCK_OPS) on %s: %s",
            opt_cgroup, strerror(errno));
    close(cg_fd);
    info("bid_sockops attached to cgroup %s", opt_cgroup);

    // ── 2. Load market_cc (struct_ops TCP CC) ─────────────────────────────
    info("Opening %s ...", opt_cc);
    struct bpf_object *cc_obj = bpf_object__open(opt_cc);
    if (!cc_obj)
        die("bpf_object__open(%s): %s", opt_cc, strerror(errno));

    // Reuse the shared maps so market_cc reads the same live auction state
    // that bid_sockops writes.  Without this, market_cc would always see
    // empty maps and never apply WIN cwnd.
    // sk_cc_map is the primary channel: bid_sockops writes per_socket_cwnd and
    // market_cc reads it.  bid_result_map / bid_tx_map / flow_state_map are
    // also shared so market_cc has access if its logic ever needs them.

    static const char *shared_maps[] = {
        "bid_result_map",
        "bid_tx_map",
        "flow_state_map",
        "flow_active_map",
        "market_sk_map",
        NULL
    };
    for (const char **nm = shared_maps; *nm; nm++) {
        struct bpf_map *sk_m = bpf_object__find_map_by_name(sk_obj, *nm);
        struct bpf_map *cc_m = bpf_object__find_map_by_name(cc_obj, *nm);
        if (!sk_m || !cc_m) {
            warn("shared map '%s' missing in one object – skipping reuse", *nm);
            continue;
        }
        if (bpf_map__reuse_fd(cc_m, bpf_map__fd(sk_m)) < 0)
            die("bpf_map__reuse_fd(%s): %s", *nm, strerror(errno));
        info("  reused  %-28s (fd=%d)", *nm, bpf_map__fd(sk_m));
    }

    info("Loading %s into kernel ...", opt_cc);
    if (bpf_object__load(cc_obj) < 0)
        die("bpf_object__load(%s): %s  "
            "(check 'dmesg | tail -20' for verifier errors)",
            opt_cc, strerror(errno));

    // Register as TCP CC via struct_ops
    // The map name matches the SEC(".struct_ops") variable name in market_cc.bpf.c
    struct bpf_map *so_map = bpf_object__find_map_by_name(cc_obj, "market_cc");
    if (!so_map)
        die("struct_ops map 'market_cc' not found in %s", opt_cc);

    struct bpf_link *cc_link = bpf_map__attach_struct_ops(so_map);
    if (!cc_link)
        die("bpf_map__attach_struct_ops: %s\n"
            "  'File exists' means " MARKET_CC_ALGNAME " is still registered by an earlier loader\n"
            "  (see /proc/sys/net/ipv4/tcp_available_congestion_control). Clear it with:\n"
            "    sudo bpftool struct_ops unregister name market_cc; sudo rm -rf /sys/fs/bpf/bid\n"
            "  Otherwise libbpf >= 0.7 is required.",
            strerror(errno));

    if (bpf_link__pin(cc_link, cc_pin) < 0)
        warn("pin market_cc link → %s: %s", cc_pin, strerror(errno));

    info("market_cc struct_ops registered as TCP CC '" MARKET_CC_ALGNAME "'.");
    info("BPF maps at %s/", maps_dir);
    info("Blocking until SIGTERM / SIGINT (Ctrl-C to stop) ...");

    signal(SIGTERM, on_signal);
    signal(SIGINT,  on_signal);
    while (!g_stop)
        sleep(1);

    info("Shutting down...");

    // Destroy link → unregisters market_cc TCP CC
    bpf_link__destroy(cc_link);

    // Detach sockops from cgroup
    cg_fd = open(opt_cgroup, O_RDONLY | O_DIRECTORY);
    if (cg_fd >= 0) {
        bpf_prog_detach(cg_fd, BPF_CGROUP_SOCK_OPS);
        close(cg_fd);
    }

    // Remove pin directory (best-effort; maps keep existing fds alive
    // until all processes that opened them close their fds).
    char rmcmd[600];
    snprintf(rmcmd, sizeof(rmcmd), "rm -rf '%s'", opt_pin_dir);
    (void)system(rmcmd);

    bpf_object__close(cc_obj);
    bpf_object__close(sk_obj);

    info("Done.");
    return 0;
}
