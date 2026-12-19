// SPDX-License-Identifier: GPL-2.0
//
// bid_logger.c  –  Consume the Market TCP BPF ring buffer and log to CSV
//
// Reads events emitted by bid_sockops.bpf.c into bid_event_rb and prints one
// CSV row per ACK.  Default output file is bid_rcvd.log (append mode) so all
// flows and threads from all runs accumulate in a single payment log.
//
// Usage:
//   ./bid_logger [--rb <ringbuf_pin>] [--out <file>] [--count <N>] [--verbose]
//               [--overwrite]
//
// Defaults:
//   ringbuf pin = /sys/fs/bpf/bid/maps/bid_event_rb
//   output      = bid_rcvd.log (append)
//
// The "datareq" column is the payment that the switch charges the flow for
// each data byte it wins the auction for.  Summing datareq across all ACKs
// for a flow gives its total payment.
//
// CSV columns:
//   ts_ns, cookie, bid, datareq, flowid, auctionflag, hop_data,
//   win, probe, grey_hop, curr_hop, lose_hop, rate_mbps, rtt_us
//
// Requires: bid_loader running (ring buffer must be pinned at the path above).

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include "bid_common.h"

// ── Defaults ──────────────────────────────────────────────────────────────

#define DEFAULT_RB_PIN   "/sys/fs/bpf/bid/maps/bid_event_rb"
#define DEFAULT_OUT_FILE "bid_rcvd.log"   // appended by default

// ── Global state ──────────────────────────────────────────────────────────

static FILE          *g_out       = NULL;
static volatile int   g_stop      = 0;
static long           g_count     = 0;   // 0 = unlimited
static long           g_printed   = 0;
static int            g_verbose   = 0;
static int            g_overwrite = 0;   // 1 = "w" mode instead of "a"

static void handle_sig(int s) { (void)s; g_stop = 1; }

// ── Ring buffer callback ───────────────────────────────────────────────────

static int handle_event(void *ctx, void *data, size_t data_sz)
{
    (void)ctx;
    if (data_sz < sizeof(struct bid_event)) return 0;

    const struct bid_event *ev = data;

    // Unpack BID option bytes
    uint32_t bid     = ((uint32_t)ev->bid_opt[BID_OPT_OFF_BID    ] << 24)
                     | ((uint32_t)ev->bid_opt[BID_OPT_OFF_BID + 1] << 16)
                     | ((uint32_t)ev->bid_opt[BID_OPT_OFF_BID + 2] <<  8)
                     |  (uint32_t)ev->bid_opt[BID_OPT_OFF_BID + 3];
    uint16_t datareq = ((uint16_t)ev->bid_opt[BID_OPT_OFF_DATAREQ    ] << 8)
                     |  (uint16_t)ev->bid_opt[BID_OPT_OFF_DATAREQ + 1];
    uint16_t flowid  = ((uint16_t)ev->bid_opt[BID_OPT_OFF_FLOWID    ] << 8)
                     |  (uint16_t)ev->bid_opt[BID_OPT_OFF_FLOWID + 1];
    uint8_t  flag    = ev->bid_opt[BID_OPT_OFF_FLAG];
    uint8_t  hop_data = ev->bid_opt[BID_OPT_OFF_HOPDATA];

    uint8_t  win      = (flag & AUC_FLAG_WIN)   ? 1 : 0;
    uint8_t  probe    = (flag & AUC_FLAG_PROBE) ? 1 : 0;
    uint8_t  grey_hop = AUC_GREY_HOP_DECODE(flag);
    uint8_t  curr_hop = HOPDATA_CURR(hop_data);
    uint8_t  lose_hop = HOPDATA_LOSE(hop_data);
    double   rate_mbps = (double)ev->rate_bps / 1e6;
    uint32_t rtt_us    = ev->rtt_us;

    fprintf(g_out,
            "%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.2f,%u\n",
            (unsigned long long)ev->ts_ns,
            (unsigned long long)ev->cookie,
            bid, datareq, flowid, flag, hop_data,
            win, probe, grey_hop, curr_hop, lose_hop,
            rate_mbps, rtt_us);

    if (g_verbose) {
        printf("ts=%llu cookie=%016llx fid=%-3u bid=%-5u datareq=%-5u "
               "WIN=%u PROBE=%u grey=%u curr=%u lose=%u rate=%.1fMbps rtt=%uus\n",
               (unsigned long long)ev->ts_ns,
               (unsigned long long)ev->cookie,
               flowid, bid, datareq,
               win, probe, grey_hop, curr_hop, lose_hop,
               rate_mbps, rtt_us);
    }

    g_printed++;
    if (g_count > 0 && g_printed >= g_count)
        g_stop = 1;

    return 0;
}

// ── main ──────────────────────────────────────────────────────────────────

static void usage(const char *prog)
{
    fprintf(stderr,
"Usage: %s [--rb <pin>] [--out <file>] [--count <N>] [--verbose] [--overwrite]\n"
"\n"
"  --rb        <pin>   pinned ring buffer path (default: " DEFAULT_RB_PIN ")\n"
"  --out       <file>  output file (default: " DEFAULT_OUT_FILE ", append mode)\n"
"  --count     <N>     stop after N events (default: run until Ctrl-C)\n"
"  --verbose           also print human-readable lines to stdout\n"
"  --overwrite         open output in write mode instead of append\n"
"\n"
"Default output is bid_rcvd.log opened in APPEND mode so multiple flows\n"
"and experiment runs all accumulate in the same file.  The 'datareq' column\n"
"is the per-ACK payment the switch charges each winning flow.\n"
"\n"
"CSV header: ts_ns,cookie,bid,datareq,flowid,auctionflag,hop_data,"
            "win,probe,grey_hop,curr_hop,lose_hop,rate_mbps,rtt_us\n",
        prog);
}

int main(int argc, char **argv)
{
    const char *opt_rb  = DEFAULT_RB_PIN;
    const char *opt_out = DEFAULT_OUT_FILE;

    for (int i = 1; i < argc; i++) {
        if      (!strcmp(argv[i], "--rb")        && i+1 < argc) opt_rb  = argv[++i];
        else if (!strcmp(argv[i], "--out")       && i+1 < argc) opt_out = argv[++i];
        else if (!strcmp(argv[i], "--count")     && i+1 < argc) g_count = atol(argv[++i]);
        else if (!strcmp(argv[i], "--verbose"))                  g_verbose   = 1;
        else if (!strcmp(argv[i], "--overwrite"))                g_overwrite = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(argv[0]); return 0;
        }
    }

    // Open output in append mode by default; --overwrite forces "w".
    // If opt_out == "-" write to stdout.
    if (strcmp(opt_out, "-") == 0) {
        g_out = stdout;
    } else {
        const char *mode = g_overwrite ? "w" : "a";
        g_out = fopen(opt_out, mode);
        if (!g_out) { perror(opt_out); return 1; }
    }

    // Write CSV header only when creating a new file (or overwriting).
    // In append mode, skip header if file already has content so column
    // names don't repeat across multiple bid_logger invocations.
    {
        int write_header = g_overwrite || (g_out == stdout);
        if (!write_header && g_out != stdout) {
            long pos = ftell(g_out);
            write_header = (pos == 0);
        }
        if (write_header) {
            fprintf(g_out,
                    "ts_ns,cookie,bid,datareq,flowid,auctionflag,hop_data,"
                    "win,probe,grey_hop,curr_hop,lose_hop,rate_mbps,rtt_us\n");
            fflush(g_out);
        }
    }

    // Open pinned ring buffer
    int rb_fd = bpf_obj_get(opt_rb);
    if (rb_fd < 0) {
        fprintf(stderr, "Cannot open ring buffer %s: %s\n"
                        "  (is bid_loader running?)\n",
                opt_rb, strerror(errno));
        return 1;
    }

    // Set up libbpf ring buffer consumer
    struct ring_buffer *rb = ring_buffer__new(rb_fd, handle_event, NULL, NULL);
    if (!rb) {
        fprintf(stderr, "ring_buffer__new failed: %s\n", strerror(errno));
        close(rb_fd);
        return 1;
    }

    signal(SIGTERM, handle_sig);
    signal(SIGINT,  handle_sig);

    printf("[bid_logger] consuming %s → %s (%s)\n",
           opt_rb, opt_out,
           g_overwrite ? "overwrite" : "append");

    // Poll loop: 100 ms timeout so SIGINT is responsive
    while (!g_stop) {
        int err = ring_buffer__poll(rb, 100);
        if (err < 0 && err != -EINTR) {
            fprintf(stderr, "ring_buffer__poll: %s\n", strerror(-err));
            break;
        }
    }

    printf("[bid_logger] %ld events logged.\n", g_printed);

    ring_buffer__free(rb);
    close(rb_fd);
    if (g_out && g_out != stdout) fclose(g_out);
    return 0;
}

