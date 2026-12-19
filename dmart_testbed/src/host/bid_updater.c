// bid_updater.c  –  Update the bid value for a sender socket in bid_tx_map
//
// Run this from any process that knows the sender socket fd (e.g. your
// traffic generator or congestion-control daemon).  It reads the socket's
// kernel cookie via SO_COOKIE and writes the bid into the shared BPF map.
//
// Usage:
//   sudo ./bid_updater <sock_fd> <flowid> <initial_bid>
//
//   sock_fd     : file descriptor of the sender TCP socket
//   flowid      : 16-bit flow identifier (< 128 recommended for P4 register)
//   initial_bid : starting bid value (32-bit unsigned)
//
// The program then loops, calling compute_bid_from_stats() every 1 ms to
// recompute the bid and update the map.  Replace that function with your
// own logic (e.g. read RTT, throughput, or fairness metrics).
//
// To register a socket without looping, call register_socket() once and exit.

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <linux/types.h>
#include <bpf/bpf.h>

// Shared map value layout (struct bid_tx_val) comes from bid_common.h so it
// always matches bid_sockops.bpf.c.  Do NOT redefine it locally: the kernel
// copies the map's full value size on update, so a smaller local struct
// would write stack garbage into ush / n_threads / is_probe.
#include "bid_common.h"

#define MAP_PIN_PATH  "/sys/fs/bpf/bid/maps/bid_tx_map"

// ── Replace with your flow-stats-based bid computation ───────────────────
//
// Examples:
//   • Return a constant (static priority).
//   • Read /proc/net/tcp to get RTT estimates.
//   • Use a shared memory segment written by your sender application.
//   • Interface with a Python/ML controller via a named pipe.
static uint32_t compute_bid_from_stats(uint16_t flowid)
{
    (void)flowid;
    // Placeholder: return a constant bid.  Replace this.
    return 500;
}

// ── Get the kernel socket cookie for an fd ───────────────────────────────
static int get_cookie(int sock_fd, uint64_t *cookie_out)
{
    socklen_t len = sizeof(*cookie_out);
    if (getsockopt(sock_fd, SOL_SOCKET, SO_COOKIE, cookie_out, &len) != 0) {
        perror("getsockopt(SO_COOKIE)");
        return -1;
    }
    return 0;
}

// ── One-shot registration (write enabled=1, initial bid) ─────────────────
int register_socket(int map_fd, int sock_fd, uint16_t flowid, uint32_t bid)
{
    uint64_t cookie;
    if (get_cookie(sock_fd, &cookie) != 0) return -1;

    struct bid_tx_val val = {
        .bid       = bid,
        .flowid    = flowid,
        .enabled   = 1,
        .n_threads = 1,
    };
    if (bpf_map_update_elem(map_fd, &cookie, &val, BPF_ANY) != 0) {
        perror("bpf_map_update_elem");
        return -1;
    }
    printf("Registered sock_fd=%d cookie=0x%016llx flowid=%u bid=%u\n",
           sock_fd, (unsigned long long)cookie, flowid, bid);
    return 0;
}

// ── Deregister (remove from map so no BID option is written) ─────────────
int deregister_socket(int map_fd, int sock_fd)
{
    uint64_t cookie;
    if (get_cookie(sock_fd, &cookie) != 0) return -1;
    bpf_map_delete_elem(map_fd, &cookie);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr,
            "Usage: %s <sock_fd> <flowid> <initial_bid>\n"
            "\n"
            "  sock_fd     : TCP sender socket file descriptor\n"
            "  flowid      : flow identifier (0-127)\n"
            "  initial_bid : starting bid value\n",
            argv[0]);
        return 1;
    }

    int      sock_fd     = atoi(argv[1]);
    uint16_t flowid      = (uint16_t)atoi(argv[2]);
    uint32_t initial_bid = (uint32_t)atol(argv[3]);

    // ── Open the pinned map ──────────────────────────────────────────── //
    int map_fd = bpf_obj_get(MAP_PIN_PATH);
    if (map_fd < 0) {
        fprintf(stderr, "bpf_obj_get(%s): %s\n"
                        "  (is bid_loader running?)\n",
                MAP_PIN_PATH, strerror(errno));
        return 1;
    }

    // ── Register socket with initial bid ─────────────────────────────── //
    if (register_socket(map_fd, sock_fd, flowid, initial_bid) != 0)
        return 1;

    // ── Bid update loop ───────────────────────────────────────────────── //
    // Update the bid every 1 ms based on current flow stats.
    // The BPF program reads the latest value from the map on each outgoing
    // data packet, so there is no synchronisation issue.
    uint64_t cookie;
    if (get_cookie(sock_fd, &cookie) != 0) return 1;

    printf("Updating bid every 1 ms.  Ctrl-C to stop.\n");

    struct bid_tx_val val = {
        .flowid    = flowid,
        .enabled   = 1,
        .n_threads = 1,
    };

    while (1) {
        val.bid = compute_bid_from_stats(flowid);
        if (bpf_map_update_elem(map_fd, &cookie, &val, BPF_EXIST) != 0) {
            // Socket may have been closed; stop updating.
            fprintf(stderr, "update failed: %s  (socket closed?)\n",
                    strerror(errno));
            break;
        }
        usleep(1000);   // 1 ms
    }

    close(map_fd);
    return 0;
}
