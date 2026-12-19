// flow_gen.c  –  TCP flow generator with Poisson arrivals and CDF-sampled sizes
//
// Flows arrive according to a Poisson process (exponential inter-arrival times).
// Flow sizes are drawn by inverse-CDF sampling from a user-supplied CDF file.
// Each flow registers its socket with the eBPF bid_sockops program so the
// Market BID TCP option is written automatically on every outgoing data segment.
//
// ── Modes ─────────────────────────────────────────────────────────────────
//
//   Poisson generator (primary mode):
//     ./flow_gen --poisson <dst_ip> <port> --rate <λ> --cdf long.cdf [opts]
//     ./flow_gen --poisson <dst_ip> <port> --load <ρ> --cdf long.cdf [opts]
//
//   Single / repeated flow:
//     ./flow_gen --client  <dst_ip> <port> <size_bytes> [opts]
//
//   Pre-specified flow list:
//     ./flow_gen --config  flows.csv [opts]
//
//   Receiver:
//     ./flow_gen --server  <port>
//
// ── Options ───────────────────────────────────────────────────────────────
//   --cdf    <file>    CDF file  (size_bytes  cum_prob  per line)
//   --rate   <λ>       Poisson arrival rate in flows / second
//   --load   <ρ>       target offered load  0.0–1.0  (requires --cdf)
//   --link   <bps>     link speed for --load (default 10e9)
//   --total  <n>       stop after n flows  (default: run until Ctrl-C)
//   --dur    <s>       stop after s seconds
//   --bid    <val>     static bid value (default 500)
//   --fid    <id>      starting flowid  0-127 (default: auto)
//   --n      <cnt>     repeat --client flow n times
//   --gap    <ms>      gap between --client flows
//   --srpt             SRPT bid: max(1, 6000 - floor(total_unacked_bytes / 65536))
//   --seed   <s>       RNG seed (default: time-based)
//   --log    <file>    append per-flow CSV results to file
//
// ── CDF file format ───────────────────────────────────────────────────────
//   Lines beginning with '#' are comments.
//   Each data line: <size_bytes>  <cumulative_probability>
//   Example:
//     1024    0.1
//     8192    0.3
//     65536   0.7
//     524288  0.95
//     10485760 1.0
//
// ── BPF maps required ─────────────────────────────────────────────────────
//   /sys/fs/bpf/bid/maps/bid_tx_map      – bid_loader must be running
//   /sys/fs/bpf/bid/maps/bid_result_map

#define _GNU_SOURCE
#include <sys/resource.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <bpf/bpf.h>

// Linux exposes SIOCOUTQ as an alias of TIOCOUTQ.  Some libc header sets only
// publish TIOCOUTQ; keep the source buildable on those systems as well.
#ifndef SIOCOUTQ
#ifdef TIOCOUTQ
#define SIOCOUTQ TIOCOUTQ
#else
#define SIOCOUTQ 0x5411
#endif
#endif

#ifndef SIOCOUTQNSD
#define SIOCOUTQNSD 0x894B
#endif

// ── BPF map paths ─────────────────────────────────────────────────────────
#define BID_TX_MAP_PATH      "/sys/fs/bpf/bid/maps/bid_tx_map"
#define BID_RESULT_MAP_PATH  "/sys/fs/bpf/bid/maps/bid_result_map"

// bid_common.h provides bid_result_val (shared with BPF programs) and
// AUC_FLAG_WIN / AUC_FLAG_LOSE constants.
#include "bid_common.h"
#include "probe_debug.h"

// bid_common.h (included above) defines struct bid_tx_val, bid_result_val,
// flow_state_val, and all AUC_FLAG_* / TCPOPT_BID constants used below.

// ── Constants ────────────────────────────────────────────────────────────
#define AUC_WIN                AUC_FLAG_WIN   // alias for bid_common.h constant
#define MAX_BID                6000u
static unsigned long g_srpt_quantum = 65536UL;
#define DEFAULT_BID            500u
#define SEND_BUF_SIZE          (64 * 1024)
#define MAX_STATIC_FLOWS       4096      // upper bound for --config / --client --n
#define MAX_CONCURRENT         1024      // max live Poisson flows at once (semaphore)
#define DEFAULT_LINK_BPS       10000000000.0   // 10 Gbps
// Number of parallel data TCP sockets per logical flow.  All share the same
// flowid so the P4 switch treats them as one flow.  The probe thread is
// additional and does NOT count toward N_DATA_THREADS_DEFAULT.
#define N_DATA_THREADS_DEFAULT 8

typedef enum { STRATEGY_STATIC, STRATEGY_SRPT, STRATEGY_DEADLINE } bid_strategy_t;

// ── Per-experiment strategy mix (settable via --pct-srpt / --pct-deadline) ──
// Percentages; remainder (100 - pct_srpt - pct_deadline) uses STRATEGY_STATIC.
static int  g_pct_srpt     = 100;
static int  g_pct_deadline =   0;
static long g_dl_min_us    = 200;   // tightest deadline slack (µs)
static long g_dl_max_us    = 1000;  // loosest deadline slack (µs)
static const char *g_baseline_cc = "reno";
static int  g_reno_mode    = 0;     // 1 = plain TCP Reno (no BPF maps, no BID option)

// ── Shared state between data and probe threads (heap-allocated per flow) ────
// The probe thread periodically reads current_bid and updates its bid_tx_map
// entry so the probe packet always carries the latest (e.g. deadline) bid.
//
struct flow_shared_state {
    _Atomic uint32_t current_bid;     // latest bid; written by data thread
    long total_bytes;
    _Atomic long acknowledged_bytes;
    _Atomic int data_sockets_remaining;
    pthread_mutex_t active_lock;
    uint32_t active_connections;
    uint16_t active_fid;
    int dl_enabled;
    double dl_deadline_us;
    double dl_duration_us;
    int ready_enabled, ready_expected;
    _Atomic int ready_count;
    _Atomic long ready_us;
    _Atomic long dl_transmitted;
    _Atomic int probe_error;
    _Atomic int      done;            // 1 → probe thread should exit
    _Atomic uint32_t probe_win_pkts;
    _Atomic uint32_t probe_lose_pkts;
    _Atomic int      probe_has_won;   // 1 after first WIN probe ACK
};


/* Called once when a DATA socket has submitted all payload to the network
 * stack below TCP. ACKs and retransmissions may still be outstanding. */
static void data_transmission_done(struct flow_shared_state *shared)
{
    if (shared && atomic_fetch_sub(&shared->data_sockets_remaining, 1) == 1)
        atomic_store(&shared->done, 1);
}

static void report_transmission(struct flow_shared_state *shared, long submitted,
                                long quota, int unsent, int *reported)
{
    if (!*reported && submitted == quota && unsent == 0) {
        *reported = 1;
        data_transmission_done(shared);
    }
}

// ── CDF table ─────────────────────────────────────────────────────────────

struct cdf_entry {
    long   size_bytes;
    double prob;        // cumulative probability [0,1]
};

struct cdf_table {
    struct cdf_entry *e;
    int               n;
    double            mean_bytes;   // E[size], computed on load
};

// Load a CDF from file.  Returns 0 on success.
static int cdf_load(const char *path, struct cdf_table *tbl)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return -1; }

    int    cap = 256;
    tbl->e = malloc((size_t)cap * sizeof(*tbl->e));
    tbl->n = 0;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        /* Accept both "size prob" (space) and "size,prob" (comma) formats. */
        char *comma = strchr(line, ',');
        if (comma) *comma = ' ';
        long   sz; double p;
        if (sscanf(line, "%ld %lf", &sz, &p) != 2) continue;
        if (tbl->n == cap) {
            cap *= 2;
            tbl->e = realloc(tbl->e, (size_t)cap * sizeof(*tbl->e));
        }
        tbl->e[tbl->n].size_bytes = sz;
        tbl->e[tbl->n].prob       = p;
        tbl->n++;
    }
    fclose(f);

    if (tbl->n == 0) {
        fprintf(stderr, "%s: no valid entries\n", path);
        return -1;
    }

    // Compute E[size] = sum of size * P(size in bin)
    double mean = 0.0;
    double prev = 0.0;
    for (int i = 0; i < tbl->n; i++) {
        double bin_prob = tbl->e[i].prob - prev;
        mean += tbl->e[i].size_bytes * bin_prob;
        prev  = tbl->e[i].prob;
    }
    tbl->mean_bytes = mean;

    printf("CDF loaded: %d entries  mean=%.0f B  min=%ld B  max=%ld B\n",
           tbl->n, tbl->mean_bytes,
           tbl->e[0].size_bytes, tbl->e[tbl->n-1].size_bytes);
    return 0;
}

// Inverse-CDF sampling.  u ∈ [0,1).  Linear interpolation between entries.
static long cdf_sample(const struct cdf_table *tbl, double u)
{
    if (u <= tbl->e[0].prob) return tbl->e[0].size_bytes;
    for (int i = 1; i < tbl->n; i++) {
        if (u <= tbl->e[i].prob) {
            // Linear interpolation in log space for heavy-tailed CDFs
            double lo_p = tbl->e[i-1].prob,  hi_p = tbl->e[i].prob;
            long   lo_s = tbl->e[i-1].size_bytes, hi_s = tbl->e[i].size_bytes;
            double t = (u - lo_p) / (hi_p - lo_p);   // 0..1 within bucket
            return (long)(lo_s + t * (hi_s - lo_s));
        }
    }
    return tbl->e[tbl->n-1].size_bytes;
}

static void cdf_free(struct cdf_table *tbl) { free(tbl->e); tbl->e = NULL; tbl->n = 0; }

// ── Thread-safe RNG ───────────────────────────────────────────────────────
// Each thread gets its own drand48_r state seeded from the global seed + tid.

static unsigned long g_seed = 0;

static double rand_uniform(struct drand48_data *rng)
{
    double v; drand48_r(rng, &v);
    // Avoid exactly 0 (log(0) = -inf) and 1 (CDF boundary)
    if (v < 1e-15) v = 1e-15;
    if (v > 1.0 - 1e-15) v = 1.0 - 1e-15;
    return v;
}

// Exponential inter-arrival time for Poisson(rate) process.
// Returns time in nanoseconds.
static long poisson_iat_ns(double rate, struct drand48_data *rng)
{
    return (long)(-log(rand_uniform(rng)) / rate * 1e9);
}

// ── Nanosecond sleep ──────────────────────────────────────────────────────

static void sleep_ns(long ns)
{
    struct timespec ts = { .tv_sec = ns / 1000000000L, .tv_nsec = ns % 1000000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR);
}

static long now_us(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000L;
}

#include "flow_timing.h"

/* One notification per connected socket; no waiting or synchronization
 * barrier. Early connections may send while the remaining sockets connect. */
static void connection_ready(struct flow_shared_state *sh)
{
    if (!sh || !sh->ready_enabled) return;
    if (atomic_fetch_add(&sh->ready_count, 1) + 1 == sh->ready_expected)
        atomic_store(&sh->ready_us, now_us());
}

// ── Global BPF map fds ────────────────────────────────────────────────────

static int g_tx_map_fd     = -1;
static int g_result_map_fd = -1;
static int g_active_map_fd = -1;

/* Only completion/failed-start paths take this lock, never the send/probe loop.
 * Serialize decrement + map publication to prevent stale counts winning a race. */
static void active_connection_finished(struct flow_shared_state *sh)
{
    if(!sh)return;
    pthread_mutex_lock(&sh->active_lock);
    if(sh->active_connections){
        sh->active_connections--;
        if(g_active_map_fd>=0 && bpf_map_update_elem(g_active_map_fd,&sh->active_fid,&sh->active_connections,BPF_EXIST)){
            perror("publish active data connection count");
            atomic_store(&sh->probe_error,1);
        }
    }
    pthread_mutex_unlock(&sh->active_lock);
}
static void active_flow_cleanup(struct flow_shared_state *sh)
{
    if(g_active_map_fd>=0)bpf_map_delete_elem(g_active_map_fd,&sh->active_fid);
    pthread_mutex_destroy(&sh->active_lock);
}


// ── Global result collector ───────────────────────────────────────────────

struct flow_result {
    int      id;
    uint16_t flowid;
    long     size_bytes;
    long     bytes_sent;   // actual bytes written to socket
    long     fct_us;       // flow completion time
    long     arrive_us;    // when the flow arrived (relative to experiment start)
    uint32_t win_pkts;
    uint32_t lose_pkts;
    int      error;
    long long start_ns, end_ns, ready_ns, deadline_ns;
};

static struct flow_result *g_results  = NULL;
static int                 g_nres     = 0;
static int                 g_nres_cap = 0;
static pthread_mutex_t     g_res_lock = PTHREAD_MUTEX_INITIALIZER;

static void collect_result(const struct flow_result *r)
{
    pthread_mutex_lock(&g_res_lock);
    if (g_nres == g_nres_cap) {
        g_nres_cap = g_nres_cap ? g_nres_cap * 2 : 1024;
        g_results  = realloc(g_results, (size_t)g_nres_cap * sizeof(*g_results));
    }
    g_results[g_nres++] = *r;
    pthread_mutex_unlock(&g_res_lock);
}

// Optional per-flow CSV log file (one line per completed flow)
static FILE            *g_log_fp   = NULL;
static pthread_mutex_t  g_log_lock = PTHREAD_MUTEX_INITIALIZER;

static void log_result(const struct flow_result *r)
{
    if (!g_log_fp) return;
    pthread_mutex_lock(&g_log_lock);
    fprintf(g_log_fp, "%d,%u,%ld,%ld,%ld,%u,%u,%d,%lld,%lld,%lld,%lld\n",
            r->id, r->flowid, r->size_bytes,
            r->fct_us, r->arrive_us,
            r->win_pkts, r->lose_pkts, r->error, r->start_ns, r->end_ns, r->ready_ns, r->deadline_ns);
    fflush(g_log_fp);
    pthread_mutex_unlock(&g_log_lock);
}

// ── Bandwidth time-series log ─────────────────────────────────────────────
//
// Each data socket periodically records bytes ACKed by TCP.  Do not measure
// send() return values: send() only reports bytes copied into the kernel socket
// buffer, so eight large socket buffers can appear to transmit at hundreds of
// Gbps on a 50-Gbps link.  SIOCOUTQ reports bytes still awaiting ACK; its
// decrease therefore measures delivered TCP goodput.
// All sockets for the same flow share the same flow_id and flowid, so the
// Python plot script bins and sums them to produce one aggregate curve per flow.
//
// CSV columns: ts_us, flow_id, flowid, bytes, interval_us, win
//   ts_us       – flow-relative timestamp (µs from flow start)
//   flow_id     – sequential flow index (matches FCT log)
//   flowid      – 16-bit flowid used in BID TCP option
//   bytes       – TCP-ACKed payload bytes in this interval
//   interval_us – actual interval duration (µs)
//   win         – 1 if the probe reports WIN at sample time, else 0

static FILE          *g_bwlog_file     = NULL;
static long           g_bw_interval_us = 10000L;   // default 10 ms
static pthread_mutex_t g_bw_lock       = PTHREAD_MUTEX_INITIALIZER;

static void bw_log_init(const char *path, long interval_us)
{
    g_bw_interval_us = interval_us > 0 ? interval_us : 10000L;
    if (!path) return;

    g_bwlog_file = fopen(path, "w");
    if (!g_bwlog_file) { perror(path); return; }
    fprintf(g_bwlog_file, "ts_us,flow_id,flowid,bytes,interval_us,win\n");
    fflush(g_bwlog_file);
}

// Write one sample to the CSV immediately (thread-safe, mutex-protected).
// Called only from run_data_sub(); probe sockets do NOT call this.
static void
bw_record(int flow_id, uint16_t flowid,
          long bytes, long interval_us, long ts_us, uint8_t win)
{
    if (!g_bwlog_file) return;
    pthread_mutex_lock(&g_bw_lock);
    fprintf(g_bwlog_file, "%ld,%d,%u,%ld,%ld,%u\n",
            ts_us, flow_id, (unsigned)flowid,
            bytes, interval_us, (unsigned)win);
    fflush(g_bwlog_file);
    pthread_mutex_unlock(&g_bw_lock);
}

// Close the log file at experiment end.
static void bw_flush(void)
{
    if (!g_bwlog_file) return;
    pthread_mutex_lock(&g_bw_lock);
    fclose(g_bwlog_file);
    g_bwlog_file = NULL;
    pthread_mutex_unlock(&g_bw_lock);
    printf("Bandwidth log closed.\n");
}

// ── Concurrency limiter (semaphore) ───────────────────────────────────────

static atomic_int g_live_flows = 0;

// ── Flowid auto-assignment ────────────────────────────────────────────────
// Each flow gets a random 16-bit flowid in [1, 65534].
// 0 and 65535 are reserved (switch uses 0 to mean "slot empty").
// With at most ~20 concurrent flows across all servers, the birthday-problem
// collision probability is ≈20²/(2×65534) < 0.003% — negligible.
//
// IMPORTANT: uses its own RNG state seeded from getpid()^time(NULL), which
// is independent of the main --seed so different servers/runs always produce
// different flowids even when --seed is identical across machines.
// Use --fid <id> to pin a specific flowid for deterministic testing.

static uint16_t alloc_fid(void)
{
    // Private RNG state: initialised once, independent of the main lrand48().
    static unsigned int fid_seed = 0;
    if (fid_seed == 0)
        fid_seed = (unsigned int)getpid() ^ (unsigned int)time(NULL);

    uint16_t fid;
    do {
        fid = (uint16_t)(1 + (rand_r(&fid_seed) % 65534));  // [1, 65534]
    } while (fid == 0 || fid == 65535);
    return fid;
}

// ── BPF helpers ───────────────────────────────────────────────────────────

static int get_cookie(int fd, uint64_t *cookie)
{
    socklen_t len = sizeof(*cookie);
    return getsockopt(fd, SOL_SOCKET, SO_COOKIE, cookie, &len);
}

// Register a data socket.  n_threads = total parallel sockets for this flow
// (used by market_cc to split agg_cwnd evenly).
static int register_flow_bpf(int fd, uint16_t fid, uint32_t bid,
                              uint8_t n_threads, uint64_t *ck_out)
{
    uint64_t ck;
    if (get_cookie(fd, &ck) != 0) { perror("SO_COOKIE"); return -1; }

    struct bid_tx_val tv = {
        .bid       = bid,
        .flowid    = fid,
        .enabled   = 1,
        .n_threads = n_threads ? n_threads : 1,
    };
    if (bpf_map_update_elem(g_tx_map_fd, &ck, &tv, BPF_ANY) != 0) {
        perror("bid_tx_map"); return -1;
    }
    struct bid_result_val rv = {};
    bpf_map_update_elem(g_result_map_fd, &ck, &rv, BPF_ANY);

    *ck_out = ck;
    return 0;
}

// Register a probe socket.  is_probe=1 makes bid_sockops always set AUC_FLAG_PROBE.
static int register_probe_bpf(int fd, uint16_t fid, uint32_t bid, uint64_t *ck_out)
{
    uint64_t ck;
    if (get_cookie(fd, &ck) != 0) { perror("SO_COOKIE(probe)"); return -1; }

    struct bid_tx_val tv = {
        .bid       = bid,
        .flowid    = fid,
        .enabled   = 1,
        .n_threads = 1,
        .is_probe  = 1,
    };
    if (bpf_map_update_elem(g_tx_map_fd, &ck, &tv, BPF_ANY) != 0) {
        perror("bid_tx_map(probe)"); return -1;
    }
    // Probe results go into bid_result_map too (shared key=cookie).
    struct bid_result_val rv = {};
    bpf_map_update_elem(g_result_map_fd, &ck, &rv, BPF_ANY);

    *ck_out = ck;
    return 0;
}

static void deregister_flow_bpf(uint64_t ck, struct flow_result *res)
{
    struct bid_result_val rv = {};
    bpf_map_lookup_elem(g_result_map_fd, &ck, &rv);
    bpf_map_delete_elem(g_result_map_fd, &ck);
    bpf_map_delete_elem(g_tx_map_fd,     &ck);
    res->win_pkts  = rv.win_pkts;
    res->lose_pkts = rv.lose_pkts;
}

// ── Bid strategies ────────────────────────────────────────────────────────

// SRPT / static: called with remaining bytes, returns bid.
#include "srpt_table.h"

static uint32_t compute_bid(bid_strategy_t s, uint32_t static_bid, long remaining)
{
    if (s == STRATEGY_SRPT) {
        unsigned long buckets = remaining > 0 ? (unsigned long)remaining / g_srpt_quantum : 0;
        if(srpt_table_count)return srpt_table[buckets<srpt_table_count?buckets:srpt_table_count-1];
        return buckets >= MAX_BID ? 1 : MAX_BID - (uint32_t)buckets;
    }
    return static_bid;
}

/* Each data socket contributes only newly acknowledged payload. Publication
 * is monotone so concurrent socket updates cannot overwrite a newer bid. */
static void srpt_ack_progress(struct flow_shared_state *sh, long acked,
                              long *reported)
{
    if (!sh || acked <= *reported) return;
    long delta = acked - *reported;
    *reported = acked;
    long total = atomic_fetch_add(&sh->acknowledged_bytes, delta) + delta;
    long remaining = total >= sh->total_bytes ? 0 : sh->total_bytes - total;
    uint32_t bid = compute_bid(STRATEGY_SRPT, 0, remaining);
    uint32_t old = atomic_load(&sh->current_bid);
    while (old < bid && !atomic_compare_exchange_weak(&sh->current_bid, &old, bid)) { }
}

// DEADLINE initial bid: tighter slack → higher bid from the very first packet.
//   bid = 999 × (max_slack − initial_slack) / max_slack + 1
// A flow with initial_slack == dl_min_us gets the highest initial bid ≈ 999.
// A flow with initial_slack == dl_max_us gets the lowest initial bid == 1.
static uint32_t compute_deadline_initial_bid(long initial_slack_us)
{
    long range = g_dl_max_us - g_dl_min_us;
    if (range <= 0 || initial_slack_us >= g_dl_max_us) return 1;
    long tightness = g_dl_max_us - initial_slack_us;
    uint32_t b = (uint32_t)(999LL * tightness / range) + 1;
    return b > 999 ? 999 : b;
}

// DEADLINE dynamic bid: called every ~100 µs with elapsed time since flow start.
//   bid = 999 × elapsed / initial_slack + 1   (ramps up toward 999 as deadline nears)
// Once elapsed ≥ initial_slack the deadline is missed; bid stays at 999.
static uint32_t compute_deadline_current_bid(long initial_slack_us, long elapsed_us)
{
    if (initial_slack_us <= 0 || elapsed_us >= initial_slack_us) return 999;
    uint32_t b = (uint32_t)(999LL * elapsed_us / initial_slack_us) + 1;
    return b > 999 ? 999 : b;
}

#include "deadline_table.h"

// ── Probe socket thread ───────────────────────────────────────────────────
//
// One probe TCP connection per logical flow.  Sends 1-byte payloads in a
// loop.  With market_cc cwnd=1 (LOSE) the kernel naturally ACK-clocks the
// next probe: send→wait for ACK (≈1 RTT)→send.  Even in WIN mode with
// cwnd=64 the rate-limiter in bid_sockops ensures only one packet per RTT
// actually carries the PROBE flag and updates curr_max on the switch.
//
// The probe thread exits when shared->done goes non-zero.

struct probe_arg {
    char                    dst_ip[64];
    int                     port;
    uint16_t                flowid;
    int                     id;         // sequential flow id (for bw log)
    uint32_t                initial_bid;
    struct flow_shared_state *shared;   // current_bid + done flag (heap-alloc'd)
    int                     tx_map_fd;
    int                     result_map_fd;
    long                    t_flow_start_us; // flow start time for relative ts
};

/* SIOCOUTQ includes unsent AND unacknowledged TCP payload. Do not use
 * SIOCOUTQNSD here: it becomes zero before the outstanding packet is ACKed.
 * Active polling trades one busy probe thread per flow for low wakeup latency.
 * A delayed ACK never causes another application probe to be queued. */
static int probe_wait_ack(int fd, struct flow_shared_state *shared)
{
    long next_error_check = now_us();
    while (!atomic_load(&shared->done)) {
        int outstanding = 0;
        if (ioctl(fd, SIOCOUTQ, &outstanding) != 0) return -1;
        if (now_us() >= next_error_check || outstanding == 0) {
            int error = 0;
            socklen_t len = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0) return -1;
            if (error) { errno = error; return -1; }
            next_error_check = now_us() + 1000;
        }
        if (outstanding == 0) return 0;
        /* Poll at approximately 5 us without scheduler-based sleeps. */
        long next_poll = now_us() + 5;
        while (!atomic_load(&shared->done) && now_us() < next_poll) { }
    }
    return 1;  /* Flow finished/cancelled; no further probe. */
}

static void *run_probe(void *arg)
{
    struct probe_arg        *pa     = arg;
    struct flow_shared_state *shared = pa->shared;

    /* Probe SYNs carry BID options too. Gate before connect/registration so
     * scheduled runs do not enter auctions during the data-start countdown. */
    long long probe_target_ns = 0;
    if (timing_gate(0, &probe_target_ns) != 0) {
        fprintf(stderr, "Probe-start gate failed or target already missed\n");
        atomic_store(&shared->probe_error,1); free(pa); return NULL;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("probe socket");
        /* shared is owned by run_flow — freeing it here corrupts the heap
         * under the feet of run_flow + data threads (double free / UAF). */
        atomic_store(&shared->probe_error,1); free(pa); return NULL;
    }

    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION,
               MARKET_CC_ALGNAME, MARKET_CC_ALGNAME_LEN);

    // If the data flow stalls and run_flow signals done, the probe's send()
    // might block indefinitely inside the loop (it only checks sh->done at the
    // top).  A 2-second send timeout ensures the probe thread unblocks and
    // exits cleanly so pthread_join(probe_tid) does not hang forever.
    struct timeval snd_tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));

    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_port   = htons((uint16_t)pa->port),
    };
    // Register in bid_tx_map BEFORE connect() so that when TCP_CONNECT_CB fires
    // and enables WRITE_HDR_OPT_CB_FLAG, the subsequent HDR_OPT_LEN_CB and
    // WRITE_HDR_OPT_CB callbacks for the SYN already find a valid entry in
    // bid_tx_map and stamp the BID option on the very first packet.
    uint64_t probe_cookie;
    if (register_probe_bpf(fd, pa->flowid, pa->initial_bid, &probe_cookie) != 0) {
        close(fd); atomic_store(&shared->probe_error,1); free(pa); return NULL;   /* shared owned by run_flow */
    }

    if (inet_pton(AF_INET, pa->dst_ip, &dst.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        perror("probe connect");
        bpf_map_delete_elem(pa->tx_map_fd,     &probe_cookie);
        bpf_map_delete_elem(pa->result_map_fd,  &probe_cookie);
        close(fd); atomic_store(&shared->probe_error,1); free(pa); return NULL;   /* shared owned by run_flow */
    }

    connection_ready(shared);

    // ACK-clocked send loop: explicitly wait for each byte to be ACKed
    // before submitting the next probe.  We also track the bid from shared->current_bid so
    // that deadline and SRPT flows always emit the latest bid on their probes.
    struct probe_debug debug;
    probe_debug_init(&debug, fd, probe_cookie);
    char     probe_byte   = 0;
    uint32_t last_bid     = pa->initial_bid;
    int      tx_fd        = pa->tx_map_fd;
    int      result_fd    = pa->result_map_fd;

    // Probe traffic is control traffic, excluded from payload bandwidth logs.

    while (!atomic_load(&shared->done)) {
        // Sync bid to the data thread's latest value (e.g. deadline ramp-up).
        uint32_t cur_bid = shared->dl_enabled ? deadline_bid_now(shared,now_us()) : (uint32_t)atomic_load(&shared->current_bid);
        if(shared->dl_enabled)atomic_store(&shared->current_bid,cur_bid);
        if (cur_bid != last_bid) {
            struct bid_tx_val upd = {
                .bid       = cur_bid,
                .flowid    = pa->flowid,
                .enabled   = 1,
                .is_probe  = 1,
                .n_threads = 1,
            };
            bpf_map_update_elem(tx_fd, &probe_cookie, &upd, BPF_EXIST);
            last_bid = cur_bid;
        }

        if (atomic_load(&shared->done)) break;
        struct probe_debug_row diagnostic = {0};
        if (g_probe_log_dir) {
            diagnostic.cpu_begin_ns=probe_clock(CLOCK_THREAD_CPUTIME_ID);
            diagnostic.begin_ns=probe_clock(CLOCK_MONOTONIC);
        }
        int n = (int)send(fd, &probe_byte, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
        int send_error = n < 0 ? errno : 0;
        if (g_probe_log_dir) diagnostic.sent_ns=probe_clock(CLOCK_MONOTONIC);
        int ack_status = -2; /* No successful send / no ACK wait. */
        if (n == 1 || (n < 0 && (send_error == EAGAIN || send_error == EWOULDBLOCK)))
            ack_status = probe_wait_ack(fd, shared);
        int wait_error = errno;
        if (g_probe_log_dir) {
            diagnostic.observed_ns=probe_clock(CLOCK_MONOTONIC);
            diagnostic.cpu_end_ns=probe_clock(CLOCK_THREAD_CPUTIME_ID);
            diagnostic.send_rc=n; diagnostic.send_errno=send_error;
            diagnostic.wait_status=ack_status;
            probe_debug_record(&debug,fd,&diagnostic);
        }
        errno=wait_error;
        if (n < 0) {
            if (send_error == EINTR) continue;
            if ((send_error == EAGAIN || send_error == EWOULDBLOCK) && ack_status == 0) continue;
            break;
        }
        if (n != 1) break;
        if (ack_status != 0) {
            if (ack_status < 0) perror("probe ACK wait");
            break;
        }

        // Publish the latest kernel auction verdict for bandwidth-log shading.
        // The old code initialized probe_has_won but never updated it, so every
        // CSV row incorrectly said LOSE even when the final summary was 99% WIN.
        {
            struct bid_result_val rv = {};
            if (bpf_map_lookup_elem(result_fd, &probe_cookie, &rv) == 0)
                atomic_store(&shared->probe_has_won,
                             (rv.last_flag & AUC_FLAG_WIN) ? 1 : 0);
        }

        // No bandwidth logging or shared bandwidth mutex on this path.
    }

    // Diagnostics are flushed only after the probe sending loop has stopped.
    probe_debug_flush(&debug, pa->flowid);

    // Harvest probe's win/lose from bid_result_map BEFORE deleting it.
    // run_flow reads these atomics after pthread_join() for the final WIN%.
    // Data sockets no longer update bid_result_map, so the probe entry is
    // the sole authoritative source of WIN/LOSE counts for this flow.
    {
        struct bid_result_val rv = {};
        bpf_map_lookup_elem(result_fd, &probe_cookie, &rv);
        atomic_store(&shared->probe_win_pkts,  rv.win_pkts);
        atomic_store(&shared->probe_lose_pkts, rv.lose_pkts);
    }

    // Deregister before closing.
    bpf_map_delete_elem(result_fd, &probe_cookie);
    bpf_map_delete_elem(tx_fd,     &probe_cookie);

    shutdown(fd, SHUT_WR);
    char drain[4096];
    while (recv(fd, drain, sizeof(drain), 0) > 0);
    close(fd);

    // shared is owned by run_flow, which joins this thread then frees it.
    free(pa);
    return NULL;
}

// ── Flow sender thread ────────────────────────────────────────────────────
//
// ── Multi-socket per flow ─────────────────────────────────────────────────
//
// Each logical flow opens N parallel TCP sockets to saturate a 100G link
// (a single socket tops out at ~12–25 Gbps on Linux).  ALL sockets share
// the same flowid so the P4 switch treats them as ONE flow in the auction.
// This is exactly like iperf -P N, but with bid-aware congestion control.
//
// Socket layout per flow:
//   • N parallel data sockets  – each sends size_bytes / N bytes;
//     together they deliver exactly size_bytes and saturate the NIC.
//     All register with bid_tx_map[cookie].flowid = fid and n_threads = N,
//     so market_cc gives each socket cwnd = agg_cwnd / N.
//   • 1 probe socket            – sends 1-byte probes every ~1 RTT;
//     TC BPF strips payload → header-only; never counted toward size_bytes.
//
// FCT = max(last socket done) − flow_start_time.
//
//   run_flow (orchestrator)
//     ├── run_socket × N   (parallel data sockets, same flowid, n_threads=N)
//     └── run_probe  × 1   (probe socket, detached)

struct flow_arg {
    int            id;
    char           dst_ip[64];
    int            port;
    long           size_bytes;
    uint32_t       static_bid;
    uint16_t       flowid;            // 0 = auto
    bid_strategy_t strategy;
    long           arrive_us;         // experiment-relative arrival time
    long           scheduled_start_us;
    long           initial_slack_us;  // deadline flow: initial slack µs (0 = N/A)
    int            n_data_threads;    // number of parallel data sockets (≥ 1)
};

#include "data_debug.h"

// ── Per-socket argument ───────────────────────────────────────────────────
// One of these is allocated per parallel data socket.
// After pthread_join, run_flow reads the output fields for aggregation.
struct data_sub_arg {
    // Inputs
    char                      dst_ip[64];
    int                       port;
    long                      my_bytes;         // this thread's byte quota
    uint16_t                  flowid;           // shared across all data threads
    int                       id;               // sequential flow id (for bw log)
    int                       n_data;           // total data threads (→ n_threads in BPF)
    uint32_t                  init_bid;
    bid_strategy_t            strategy;
    uint32_t                  static_bid;
    long                      initial_slack_us;
    int                       is_bid_master;    // 1 = thread 0 drives bid updates
    struct flow_shared_state *shared;           // bid published to probe thread
    long                      t_flow_start_us;  // flow-level start time for deadline calc

    // Outputs (written by run_data_sub before exit)
    struct data_debug debug;
    long     t_first_send_us; // measured successful first data send (monotonic)
    long     t_done_us;     // absolute µs when this thread finished sending
    long     bytes_sent;
    uint32_t win_pkts;
    uint32_t lose_pkts;
    int      error;
};

// ── Parallel socket thread ────────────────────────────────────────────────
// Each logical flow spawns N of these.  They all share the same flowid so
// the P4 switch sees them as one flow in the auction.

static void *run_data_sub_impl(void *arg)
{
    struct data_sub_arg *sa = arg;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("data_sub socket"); sa->error = 1; return NULL; }

    {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (g_reno_mode) {
            if(setsockopt(fd,IPPROTO_TCP,TCP_CONGESTION,g_baseline_cc,strlen(g_baseline_cc))) {
                fprintf(stderr,"Cannot select TCP %s: %s\n",g_baseline_cc,strerror(errno));
                close(fd);sa->error=1;return NULL;
            }
        }
        else
            setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION,
                   MARKET_CC_ALGNAME, MARKET_CC_ALGNAME_LEN);
        /* Set pacing rate immediately so fq qdisc does not throttle this
         * socket before bid_sockops fires on the first ACK.  bid_sockops
         * will reset it to PACING_WIN or PACING_LOSE on every feedback ACK. */
        //uint32_t init_pacing = PACING_WIN_PER_THREAD;
        //setsockopt(fd, SOL_SOCKET, SO_MAX_PACING_RATE,
        //           &init_pacing, sizeof(init_pacing));

	/* Start conservatively until probe feedback moves the flow to WIN. */
	//uint32_t init_pacing = PACING_LOSE_PER_THREAD;
	//setsockopt(fd, SOL_SOCKET, SO_MAX_PACING_RATE,
	//           &init_pacing, sizeof(init_pacing));
    }

    // Register in bid_tx_map BEFORE connect() so the BID option appears in SYN.
    // (TCP_CONNECT_CB fires during connect(); WRITE_HDR_OPT_CB for the SYN fires
    // right after, so bid_tx_map must be populated before connect() is called.)
    // Skipped in --reno mode: no BPF, no BID option stamping.
    uint64_t cookie = 0;
    if (!g_reno_mode) {
        if (register_flow_bpf(fd, sa->flowid, sa->init_bid,
                              (uint8_t)sa->n_data, &cookie) != 0) {
            close(fd); sa->error = 1; return NULL;
        }
    }

    {
        struct sockaddr_in dst = {
            .sin_family = AF_INET,
            .sin_port   = htons((uint16_t)sa->port),
        };
        if (inet_pton(AF_INET, sa->dst_ip, &dst.sin_addr) != 1 ||
            connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
            perror("data_sub connect");
            if (!g_reno_mode) {
                bpf_map_delete_elem(g_tx_map_fd,    &cookie);
                bpf_map_delete_elem(g_result_map_fd, &cookie);
            }
            close(fd); sa->error = 1; return NULL;
        }
    }

    // ── Send loop ─────────────────────────────────────────────────────────
    char buf[SEND_BUF_SIZE];
    memset(buf, 0xAB, sizeof(buf));

    long long start_target_ns = 0;
    if (timing_gate(sa->n_data, &start_target_ns) != 0) {
        fprintf(stderr, "Data-start barrier failed or target already missed\n");
        sa->error = 1;
        if (!g_reno_mode) {
            bpf_map_delete_elem(g_tx_map_fd, &cookie);
            bpf_map_delete_elem(g_result_map_fd, &cookie);
        }
        close(fd); return NULL;
    }
    data_debug_init(&sa->debug,now_us());
    data_debug_sample(&sa->debug,fd,now_us(),0,1);
    connection_ready(sa->shared);
    int transmission_reported = 0;
    long srpt_reported = 0;
    long dl_reported = 0;
    long progress_sample_us = now_us();
    long acked_prev = 0;
    long sample_start_us = now_us();
    int first_send = 1;
    long remaining     = sa->my_bytes;
    long last_byte_upd = 0;
    long last_time_upd = sa->t_flow_start_us;
    const long DL_BID_INTERVAL_US = 100;

    while (remaining > 0) {
        deadline_transmission_progress(sa->shared,fd,sa->bytes_sent,&dl_reported);
        long sample_now = now_us();
        data_debug_sample(&sa->debug,fd,sample_now,sa->bytes_sent,0);
        if (sa->strategy == STRATEGY_SRPT && sample_now - progress_sample_us >= 100) {
            int outq = 0;
            if (ioctl(fd, SIOCOUTQ, &outq) == 0)
                srpt_ack_progress(sa->shared, sa->bytes_sent - outq, &srpt_reported);
            progress_sample_us = sample_now;
        }
        if (g_bwlog_file && sample_now - sample_start_us >= g_bw_interval_us) {
            int outq = 0;
            if (ioctl(fd, SIOCOUTQ, &outq) == 0) {
                long acked = sa->bytes_sent - outq;
                if (acked < acked_prev) acked = acked_prev;
                bw_record(sa->id, sa->flowid, acked - acked_prev,
                          sample_now - sample_start_us,
                          sample_now - sa->t_flow_start_us,
                          sa->shared ? atomic_load(&sa->shared->probe_has_won) : 0);
                acked_prev = acked;
                sample_start_us = sample_now;
            }
        }
        int chunk = (int)(remaining < (long)sizeof(buf) ? remaining
                                                        : (long)sizeof(buf));
        long long before_send = first_send ? timing_ns(CLOCK_REALTIME) : 0;
        int n = (int)send(fd, buf, (size_t)chunk, MSG_DONTWAIT);
        if (first_send && n > 0) {
            long long after_send = timing_ns(CLOCK_REALTIME);
            sa->t_first_send_us = now_us() - (long)((after_send - before_send) / 1000);
            timing_record(sa->flowid, sa->t_flow_start_us, start_target_ns,
                          before_send, after_send, n);
            sa->debug.first_send_us=sa->t_first_send_us;
            first_send = 0;
        }
        if (n <= 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                long before=sa->debug.rows?now_us():0;
                usleep(50);
                if(sa->debug.rows){sa->debug.eagain_count++;sa->debug.eagain_sleep_us+=now_us()-before;}
                continue;
            }
            sa->error = 1;
            perror("data_sub send"); break;
        }
        remaining      -= n;
        sa->bytes_sent += n;

        // ── Bid update (thread 0 only drives bid logic; others sync) ──────
        long sent_total = sa->my_bytes - remaining;
        uint32_t new_bid = 0;

        if (sa->strategy == STRATEGY_SRPT) {
            new_bid = sa->shared ? atomic_load(&sa->shared->current_bid) : 0;
        } else if (sa->is_bid_master) {
            // Thread 0: compute and publish new bid.
            if (sa->strategy == STRATEGY_DEADLINE && sa->shared && sa->shared->dl_enabled) {
                new_bid=deadline_bid_now(sa->shared,now_us());
            } else if (sa->strategy == STRATEGY_DEADLINE && sa->initial_slack_us > 0) {
                long now_t = now_us();
                if (now_t - last_time_upd >= DL_BID_INTERVAL_US) {
                    long ready = atomic_load(&sa->shared->ready_us);
                    long elapsed = ready ? now_t - ready : 0;
                    new_bid = compute_deadline_current_bid(sa->initial_slack_us,
                                                          elapsed);
                    last_time_upd = now_t;
                }
            } else if (sent_total - last_byte_upd > SEND_BUF_SIZE / 2) {
                // SRPT: remaining = my_bytes * (total_size / total_size) — proxy
                new_bid = compute_bid(sa->strategy, sa->static_bid, remaining);
                last_byte_upd = sent_total;
            }
            if (new_bid > 0 && sa->shared)
                atomic_store(&sa->shared->current_bid, (unsigned)new_bid);
        } else {
            // Threads 1..N-1: follow bid master.
            uint32_t master_bid = sa->shared
                ? (uint32_t)atomic_load(&sa->shared->current_bid) : 0;
            if (master_bid > 0 && master_bid != sa->init_bid) {
                new_bid = master_bid;
                sa->init_bid = master_bid;  // avoid redundant updates
            }
        }

        if (new_bid > 0 && !g_reno_mode) {
            struct bid_tx_val upd = {
                .bid       = new_bid,
                .flowid    = sa->flowid,
                .enabled   = 1,
                .n_threads = (uint8_t)sa->n_data,
            };
            bpf_map_update_elem(g_tx_map_fd, &cookie, &upd, BPF_EXIST);
        }
    }

    // ── Delivery completion + bandwidth sampling ─────────────────────────
    // send() completion only means that payload entered the kernel buffer.
    // Poll SIOCOUTQ until every payload byte is acknowledged.  This yields
    // actual delivered goodput and excludes FIN/FIN-ACK retransmission time
    // from FCT (a lost FIN previously added a misleading ~200-ms TCP RTO).

    sa->debug.enqueued_us=now_us();
    data_debug_sample(&sa->debug,fd,sa->debug.enqueued_us,sa->bytes_sent,2);
    const useconds_t poll_us =
        (useconds_t)(g_bw_interval_us < 100 ? g_bw_interval_us : 100);

    for (;;) {
        data_debug_sample(&sa->debug,fd,now_us(),sa->bytes_sent,0);
        deadline_transmission_progress(sa->shared,fd,sa->bytes_sent,&dl_reported);
        if (!transmission_reported && !sa->error) {
            int unsent = 0;
            if (ioctl(fd, SIOCOUTQNSD, &unsent) != 0) {
                perror("SIOCOUTQNSD"); sa->error = 1; break;
            }
            if(unsent==0 && sa->bytes_sent==sa->my_bytes && !sa->debug.transmitted_us){
                sa->debug.transmitted_us=now_us();
                data_debug_sample(&sa->debug,fd,sa->debug.transmitted_us,sa->bytes_sent,3);
            }
            report_transmission(sa->shared, sa->bytes_sent, sa->my_bytes,
                                unsent, &transmission_reported);
        }
        int outq = 0;
        if (ioctl(fd, SIOCOUTQ, &outq) != 0) {
            perror("SIOCOUTQ");
            sa->error = 1;
            break;
        }

        long acked = sa->bytes_sent - (long)outq;
        if (acked < 0) acked = 0;
        if (acked > sa->my_bytes) acked = sa->my_bytes;
        if (outq == 0 && sa->bytes_sent == sa->my_bytes && !sa->error) {
            sa->t_done_us = now_us();

        }
        if (sa->strategy == STRATEGY_SRPT)
            srpt_ack_progress(sa->shared, acked, &srpt_reported);

        long now = now_us();
        long elapsed = now - sample_start_us;
        if (elapsed >= g_bw_interval_us || outq == 0) {
            long delta = acked - acked_prev;
            if (delta < 0) delta = 0;
            if (g_bwlog_file && (delta > 0 || outq == 0)) {
                uint8_t cur_win = sa->shared
                    ? (uint8_t)atomic_load(&sa->shared->probe_has_won) : 0;
                bw_record(sa->id, sa->flowid, delta,
                          elapsed > 0 ? elapsed : 1,
                          now - sa->t_flow_start_us, cur_win);
            }
            acked_prev = acked;
            sample_start_us = now;
        }

        if (outq == 0)
            break;
        if (!transmission_reported && !sa->error) {
            long next_check = now_us() + 5;
            while (now_us() < next_check) { }
        } else {
            usleep(poll_us > 0 ? poll_us : 1);
        }
    }

    // FCT ends when the final DATA byte is acknowledged.  Teardown is not part
    // of flow completion and close() does not need to wait for peer FIN.
    if (!sa->t_done_us) sa->t_done_us = now_us();

    sa->debug.complete_us=sa->t_done_us;
    data_debug_sample(&sa->debug,fd,now_us(),sa->bytes_sent,4);

    // Collect win/lose from BPF result map before deregistering (market mode only).
    if (!g_reno_mode) {
        struct flow_result tmp = {};
        deregister_flow_bpf(cookie, &tmp);
        sa->win_pkts  = tmp.win_pkts;
        sa->lose_pkts = tmp.lose_pkts;
    }
    shutdown(fd, SHUT_WR);
    close(fd);
    return NULL;
}

// ── Flow orchestrator thread ───────────────────────────────────────────────
// Spawns N_DATA data sub-threads + 1 probe thread, waits for all data threads,
// then signals the probe to stop.  FCT = max(sub-thread completion times).

static void *run_data_sub(void *arg)
{
    struct data_sub_arg *sa=arg;
    run_data_sub_impl(arg);
    /* The socket is closed here; success means all payload was ACKed. */
    active_connection_finished(sa->shared);
    return NULL;
}

static void *run_flow(void *arg)
{
    struct flow_arg *fa = arg;
    struct flow_result res = {
        .id         = fa->id,
        .size_bytes = fa->size_bytes,
        .arrive_us  = fa->arrive_us,
    };

    int n_data = fa->n_data_threads > 0 ? fa->n_data_threads : 1;

    // ── Flowid ─────────────────────────────────────────────────────────
    uint16_t fid = fa->flowid ? fa->flowid : alloc_fid();
    res.flowid = fid;

    // ── Initial bid ────────────────────────────────────────────────────
    uint32_t init_bid;
    if (fa->strategy == STRATEGY_DEADLINE && fa->initial_slack_us > 0)
        init_bid = compute_deadline_initial_bid(fa->initial_slack_us);
    else
        init_bid = compute_bid(fa->strategy, fa->static_bid, fa->size_bytes);

    // ── Shared state: probe ↔ data threads ────────────────────────────
    struct flow_shared_state *sh = malloc(sizeof(*sh));
    if (!sh) { res.error = 1; goto done_noprobe; }
    sh->total_bytes = fa->size_bytes;
    sh->dl_enabled = fa->strategy==STRATEGY_DEADLINE && dl_rows;
    sh->dl_duration_us=fa->size_bytes*8.0/(dl_link_gbps*1000.0)+fa->initial_slack_us;
    sh->dl_deadline_us=0;
    sh->ready_enabled=fa->strategy==STRATEGY_DEADLINE;
    sh->ready_expected=n_data+(!g_reno_mode);
    atomic_init(&sh->ready_count,0);
    atomic_init(&sh->ready_us,0);
    atomic_init(&sh->dl_transmitted,0);
    if(sh->dl_enabled)init_bid=deadline_lookup(sh->total_bytes,sh->dl_duration_us);
    atomic_init(&sh->acknowledged_bytes, 0);
    atomic_init(&sh->data_sockets_remaining, n_data);
    atomic_init(&sh->current_bid,     (unsigned)init_bid);
    atomic_init(&sh->probe_error, 0);
    atomic_init(&sh->done,            0);
    atomic_init(&sh->probe_win_pkts,  0);
    atomic_init(&sh->probe_lose_pkts, 0);
    atomic_init(&sh->probe_has_won,   0);

    pthread_mutex_init(&sh->active_lock,NULL);
    sh->active_connections=(uint32_t)n_data;
    sh->active_fid=fid;
    if(g_active_map_fd>=0 && bpf_map_update_elem(g_active_map_fd,&fid,&sh->active_connections,BPF_NOEXIST)){
        perror("initialize active connections (duplicate live flowid or stale run)");
        pthread_mutex_destroy(&sh->active_lock);free(sh);res.error=1;goto done_noprobe;
    }

    // ── Flow start timestamp ───────────────────────────────────────────
    // Captured before probe and data threads so all threads share the same
    // flow-relative time origin for bandwidth logging.
    long t_start = now_us();
    res.start_ns = timing_ns(CLOCK_REALTIME);

    // ── Probe thread ───────────────────────────────────────────────────
    // Spawned first so probes flow from the very start of the flow.
    // Skipped in --reno mode: no BPF, no probe socket needed.
    // probe_tid=0 means all later "if (probe_tid)" guards safely do nothing.
    pthread_t probe_tid = 0;
    if (!g_reno_mode) {
        struct probe_arg *pa = malloc(sizeof(*pa));
        if (pa) {
            strncpy(pa->dst_ip, fa->dst_ip, sizeof(pa->dst_ip) - 1);
            pa->port             = fa->port;
            pa->flowid           = fid;
            pa->id               = fa->id;
            pa->initial_bid      = init_bid;
            pa->shared           = sh;
            pa->tx_map_fd        = g_tx_map_fd;
            pa->result_map_fd    = g_result_map_fd;
            pa->t_flow_start_us  = t_start;

            pthread_attr_t pattr;
            pthread_attr_init(&pattr);
            if (pthread_create(&probe_tid, &pattr, run_probe, pa) != 0) {
                perror("probe pthread_create");
                free(pa);
                atomic_store(&sh->probe_error,1); res.error=1;
                probe_tid = 0;
            }
            pthread_attr_destroy(&pattr);
        } else {
            atomic_store(&sh->probe_error,1); res.error=1;
        }
    }

    // ── Data sub-threads ───────────────────────────────────────────────
    // Each thread sends (size_bytes / n_data) bytes; last thread takes the
    // remainder so the total is exact.
    struct data_sub_arg *sub_args = calloc((size_t)n_data, sizeof(*sub_args));
    pthread_t           *sub_tids = calloc((size_t)n_data, sizeof(pthread_t));
    if (!sub_args || !sub_tids) {
        res.error = 1;
        free(sub_args); free(sub_tids);
        if (sh) { atomic_store(&sh->done, 1); }
        if (probe_tid) { pthread_join(probe_tid, NULL); probe_tid = 0; }
        if (sh)        { active_flow_cleanup(sh); free(sh); sh = NULL; }
        goto done_noprobe;
    }

    long bytes_each = fa->size_bytes / n_data;

    for (int i = 0; i < n_data; i++) {
        long my_bytes = (i == n_data - 1)
                      ? (fa->size_bytes - bytes_each * (n_data - 1))
                      : bytes_each;
        strncpy(sub_args[i].dst_ip, fa->dst_ip, sizeof(sub_args[i].dst_ip) - 1);
        sub_args[i].port             = fa->port;
        sub_args[i].my_bytes         = my_bytes;
        sub_args[i].flowid           = fid;
        sub_args[i].id               = fa->id;
        sub_args[i].n_data           = n_data;
        sub_args[i].init_bid         = init_bid;
        sub_args[i].strategy         = fa->strategy;
        sub_args[i].static_bid       = fa->static_bid;
        sub_args[i].initial_slack_us = fa->initial_slack_us;
        sub_args[i].is_bid_master    = (i == 0);
        sub_args[i].shared           = sh;       // may be NULL if probe failed
        sub_args[i].t_flow_start_us  = t_start;

        if (pthread_create(&sub_tids[i], NULL, run_data_sub, &sub_args[i]) != 0) {
            perror("data pthread_create");
            sub_args[i].error = 1;
            active_connection_finished(sh);
            sub_tids[i] = 0;
        }
    }

    // ── Wait for all data threads, aggregate results ────────────────────
    long last_done_us = t_start;
    long first_send_us = 0;
    for (int i = 0; i < n_data; i++) {
        if (sub_tids[i]) pthread_join(sub_tids[i], NULL);
        if (sub_args[i].t_done_us > last_done_us)
            last_done_us = sub_args[i].t_done_us;
        if (sub_args[i].t_first_send_us && (!first_send_us || sub_args[i].t_first_send_us < first_send_us))
            first_send_us = sub_args[i].t_first_send_us;
        res.bytes_sent += sub_args[i].bytes_sent;
        // Data sockets no longer update bid_result_map; win/lose come from
        // the probe below.  Keep the loop addition so it adds 0 cleanly.
        res.win_pkts   += sub_args[i].win_pkts;
        res.lose_pkts  += sub_args[i].lose_pkts;
        if (sub_args[i].error) res.error = 1;
    }
    res.end_ns = res.start_ns + (long long)(last_done_us-t_start)*1000;
    res.fct_us = last_done_us - ((timing_start_file && first_send_us) ? first_send_us : t_start);

    free(sub_tids);

    // ── Fallback stop after joins (also covers failed data sockets) ─────
    // MUST happen after all data threads finish, not before.  Setting
    // done=1 right after pthread_create (the old code) raced with the
    // probe's connect() and caused the probe to exit immediately after
    // the handshake — before sending a single probe packet.
    if (sh) atomic_store(&sh->done, 1);

    // ── Join probe thread, collect its win/lose, free shared state ──────
    // probe_tid is joinable; join() waits for the probe to exit cleanly.
    // Only run_flow frees sh (probe never does) so there is no UAF.
    if (probe_tid) {
        pthread_join(probe_tid, NULL);
        probe_tid = 0;
        // Probe wrote authoritative win/lose into shared before exiting.
        if (sh) {
            res.win_pkts  += (uint32_t)atomic_load(&sh->probe_win_pkts);
            res.lose_pkts += (uint32_t)atomic_load(&sh->probe_lose_pkts);
            if(atomic_load(&sh->probe_error))res.error=1;
        }
    }
    for(int i=0;i<n_data;i++)
        data_debug_flush(&sub_args[i].debug,fid,i,sub_args[i].my_bytes,sub_args[i].error);
    free(sub_args);
    long ready_us=atomic_load(&sh->ready_us);
    if (ready_us) {
        res.ready_ns=res.start_ns+(long long)(ready_us-t_start)*1000;
        res.deadline_ns=res.ready_ns+(long long)(sh->dl_duration_us*1000.0+0.5);
    }
    if (sh) { active_flow_cleanup(sh); free(sh); sh = NULL; }

    {
        uint32_t tot = res.win_pkts + res.lose_pkts;
        double   wp  = tot > 0 ? 100.0 * res.win_pkts / tot : 0.0;
        printf("[%6d] fid=%-3u n=%d  size=%7ld B  FCT=%7ld us  WIN=%u(%.0f%%)  LOSE=%u status=%s\n",
               fa->id, fid, n_data, fa->size_bytes, res.fct_us,
               res.win_pkts, wp, res.lose_pkts,res.error ? "FAILED" : "OK");
    }

done_noprobe:
    collect_result(&res);
    log_result(&res);
    free(fa);
    atomic_fetch_sub(&g_live_flows, 1);
    return NULL;
}

// ── Spawn a flow thread ───────────────────────────────────────────────────

static int g_n_data_threads = N_DATA_THREADS_DEFAULT;

static void spawn_flow(const char *dst_ip, int port, long size, uint32_t bid,
                       uint16_t fid, bid_strategy_t strat, long arrive_us, int id,
                       long initial_slack_us, long scheduled_start_us)
{
    struct flow_arg *fa = malloc(sizeof(*fa));
    strncpy(fa->dst_ip, dst_ip, sizeof(fa->dst_ip) - 1);
    fa->port             = port;
    fa->size_bytes       = size;
    fa->static_bid       = bid;
    fa->flowid           = fid;
    fa->strategy         = strat;
    fa->arrive_us        = arrive_us;
    fa->id               = id;
    fa->initial_slack_us = initial_slack_us;
    fa->scheduled_start_us=scheduled_start_us?scheduled_start_us:now_us();
    fa->n_data_threads   = g_n_data_threads;

    atomic_fetch_add(&g_live_flows, 1);   // must happen before thread starts

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, run_flow, fa) != 0) {
        perror("pthread_create");
        free(fa);
        atomic_fetch_sub(&g_live_flows, 1);  // compensate for not starting
    }
    pthread_attr_destroy(&attr);
}

// ── Poisson generator ─────────────────────────────────────────────────────

static volatile int g_stop = 0;
static void handle_sig(int s) { (void)s; g_stop = 1; }

static void run_poisson(const char *dst_ip, int port,
                        double rate,               // flows/second
                        const struct cdf_table *cdf,
                        long total_flows,          // 0 = unlimited
                        long dur_us,               // 0 = unlimited
                        uint32_t bid, bid_strategy_t strat_default)
{
    struct drand48_data rng;
    srand48_r((long)g_seed, &rng);

    long t0    = now_us();
    long t_now = t0;
    int  flow_id = 0;

    printf("Poisson generator: rate=%.1f flows/s  mean_iat=%.0f us"
           "  mean_size=%.0f B\n",
           rate, 1e6 / rate, cdf->mean_bytes);
    printf("  strategy mix: srpt=%d%%  deadline=%d%%  static=%d%%\n",
           g_pct_srpt, g_pct_deadline,
           100 - g_pct_srpt - g_pct_deadline < 0 ? 0
                                                  : 100 - g_pct_srpt - g_pct_deadline);
    if (g_pct_deadline > 0)
        printf("  deadline slack: [%ld, %ld] µs\n", g_dl_min_us, g_dl_max_us);
    if (total_flows) printf("  total=%ld flows\n",  total_flows);
    if (dur_us)      printf("  duration=%.3f s\n",  dur_us / 1e6);
    printf("  fid    size(B)    FCT(us) WIN(%%) LOSE\n");

    while (!g_stop) {
        if (total_flows && flow_id >= (int)total_flows) break;
        if (dur_us      && (t_now - t0) >= dur_us)      break;

        // Sample next inter-arrival time and sleep
        long iat = poisson_iat_ns(rate, &rng);
        sleep_ns(iat);
        t_now = now_us();

        // Throttle: if too many concurrent flows, busy-wait briefly
        while (atomic_load(&g_live_flows) >= MAX_CONCURRENT && !g_stop)
            usleep(100);

        // Sample flow size from CDF
        long sz = cdf_sample(cdf, rand_uniform(&rng));
        if (sz < 1) sz = 1;

        // Sample strategy for this flow based on mix percentages.
        bid_strategy_t flow_strat = strat_default;
        long           flow_slack = 0;
        if (g_pct_srpt > 0 || g_pct_deadline > 0) {
            double u = rand_uniform(&rng) * 100.0;
            if (u < (double)g_pct_srpt) {
                flow_strat = STRATEGY_SRPT;
            } else if (u < (double)(g_pct_srpt + g_pct_deadline)) {
                flow_strat = STRATEGY_DEADLINE;
                // Uniform slack in [dl_min_us, dl_max_us]
                double s = rand_uniform(&rng);
                flow_slack = (long)(g_dl_min_us + s * (double)(g_dl_max_us - g_dl_min_us));
            } else {
                flow_strat = STRATEGY_STATIC;
            }
        }

        spawn_flow(dst_ip, port, sz, bid, 0, flow_strat,
                   t_now - t0, flow_id++, flow_slack, t_now);
    }

    // Wait for all in-flight flows to finish
    printf("Generator done (%d flows launched). Waiting for in-flight flows...\n",
           flow_id);
    while (atomic_load(&g_live_flows) > 0)
        usleep(10000);   // 10 ms polling
}

// ── Statistics ────────────────────────────────────────────────────────────

static int cmp_fct(const void *a, const void *b)
{
    long fa = ((const struct flow_result *)a)->fct_us;
    long fb = ((const struct flow_result *)b)->fct_us;
    return (fa > fb) - (fa < fb);
}

static void print_summary(void)
{
    int n = g_nres;
    if (n == 0) { printf("No completed flows.\n"); return; }

    // Filter out errors
    struct flow_result *ok = malloc((size_t)n * sizeof(*ok));
    int nok = 0;
    long total_bytes = 0;
    uint64_t total_win = 0, total_lose = 0;

    for (int i = 0; i < n; i++) {
        if (!g_results[i].error) {
            ok[nok++] = g_results[i];
            total_bytes += g_results[i].size_bytes;
            total_win   += g_results[i].win_pkts;
            total_lose  += g_results[i].lose_pkts;
        }
    }

    if (nok == 0) { printf("All flows errored.\n"); free(ok); return; }

    qsort(ok, (size_t)nok, sizeof(*ok), cmp_fct);

    long sum = 0;
    for (int i = 0; i < nok; i++) sum += ok[i].fct_us;

    long mean = sum / nok;
    long p50  = ok[(int)(nok * 0.50)].fct_us;
    long p95  = ok[(int)(nok * 0.95)].fct_us;
    long p99  = ok[(int)(nok * 0.99)].fct_us;
    long p999 = ok[(int)(nok * 0.999 < nok ? nok * 0.999 : nok - 1)].fct_us;

    double total_win_pct = (total_win + total_lose) > 0
                           ? 100.0 * total_win / (total_win + total_lose) : 0.0;

    double bw_mean_gbps = 0.0;
    double bw_p50_gbps  = 0.0;
    double bw_p95_gbps  = 0.0;
    double bw_p99_gbps  = 0.0;
    
    if (mean > 0.0)
        bw_mean_gbps = ((double)total_bytes * 8.0) / mean / 1000.0;
    if (p50 > 0.0)
        bw_p50_gbps  = ((double)total_bytes * 8.0) / p50  / 1000.0;
    if (p95 > 0.0)
        bw_p95_gbps  = ((double)total_bytes * 8.0) / p95  / 1000.0;
    if (p99 > 0.0)
        bw_p99_gbps  = ((double)total_bytes * 8.0) / p99  / 1000.0;

    printf("\n──────────────── Summary (%d/%d flows OK) ────────────────\n",
           nok, n);
    printf("  FCT  mean : %10ld us\n", sum / nok);
    printf("  FCT   p50 : %10ld us\n", p50);
    printf("  FCT   p95 : %10ld us\n", p95);
    printf("  FCT   p99 : %10ld us\n", p99);
    printf("  FCT  p999 : %10ld us\n", p999);
    printf("  FCT   min : %10ld us\n", ok[0].fct_us);
    printf("  FCT   max : %10ld us\n", ok[nok-1].fct_us);
    printf("  Total bytes sent : %ld\n", total_bytes);
    printf("  BW  mean :    %10.3f Gbps\n", bw_mean_gbps);
    printf("  BW   p50 :    %10.3f Gbps\n", bw_p50_gbps);
    printf("  BW   p95 :    %10.3f Gbps\n", bw_p95_gbps);
    printf("  BW   p99 :    %10.3f Gbps\n", bw_p99_gbps);
    printf("  Overall WIN%%     : %.1f%%  (%lu WIN / %lu LOSE ACKs)\n",
           total_win_pct, (unsigned long)total_win, (unsigned long)total_lose);

    free(ok);
}

// ── Server mode ───────────────────────────────────────────────────────────

struct srv_arg { int fd; int id; };

static void *server_drain(void *a)
{
    struct srv_arg *sa = a;
    char    buf[65536]; long total = 0; ssize_t n;
    int qa = 1;
    while ((n = recv(sa->fd, buf, sizeof(buf), 0)) > 0) {
        total += n;
        // Re-arm TCP_QUICKACK each iteration: the kernel resets it after
        // sending each ACK, so it must be set again for the next segment.
        setsockopt(sa->fd, IPPROTO_TCP, TCP_QUICKACK, &qa, sizeof(qa));
    }
    printf("[server] client %d: %ld bytes\n", sa->id, total);
    close(sa->fd); free(sa); return NULL;
}

static int run_server(int port)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {
        .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = INADDR_ANY,
    };
    if (bind(lfd, (struct sockaddr *)&a, sizeof(a)) != 0) { perror("bind"); return 1; }
    listen(lfd, 256);
    printf("[server] port %d\n", port);
    for (int id = 0;;id++) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) { perror("accept"); continue; }
        // Disable delayed ACK so every received segment is ACKed immediately.
        // Without this, cwnd=1 on the sender causes 40 ms delays per ACK,
        // collapsing throughput to ~220 KB/s on a 10G link.
        int qa = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_QUICKACK, &qa, sizeof(qa));
        struct srv_arg *sa = malloc(sizeof(*sa));
        sa->fd = cfd; sa->id = id;
        pthread_t t; pthread_create(&t, NULL, server_drain, sa); pthread_detach(t);
    }
}

// ── CSV config loader ─────────────────────────────────────────────────────

struct flow_cfg_entry {
    char     dst_ip[64];
    int      port;
    long     size_bytes;
    uint32_t bid;
    uint16_t flowid;
    int      gap_ms;
    bid_strategy_t strategy;
};

static int load_config_csv(const char *path, struct flow_cfg_entry *out,
                           int max, bid_strategy_t strat, uint32_t def_bid)
{
    FILE *f = fopen(path, "r"); if (!f) { perror(path); return -1; }
    int n = 0; char line[512];
    while (fgets(line, sizeof(line), f) && n < max) {
        if (line[0] == '#' || line[0] == '\n') continue;
        struct flow_cfg_entry e = { .strategy = strat, .bid = def_bid };
        int r = sscanf(line, "%63[^,],%d,%ld,%u,%hu,%d",
                       e.dst_ip, &e.port, &e.size_bytes,
                       &e.bid, &e.flowid, &e.gap_ms);
        if (r < 3) continue;
        out[n++] = e;
    }
    fclose(f); return n;
}

/* Saved open-loop arrivals: offset_us,dst_ip,port,size_bytes,fid.
 * Deadlines are absolute, so a late launch never shifts subsequent arrivals. */
static int run_trace(const char *path, long long start_ns, const char *dispatch_path)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return 1; }
    struct trace_row { long offset, size, slack; int port; unsigned fid; char ip[64]; };
    struct trace_row *rows = calloc(65534, sizeof(*rows));
    unsigned char used[65536] = {0};
    if (!rows) { fclose(f); return 1; }
    char line[512]; int n=0, bad=0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0]=='#' || line[0]=='\n') continue;
        if (n == 65534) { bad=1; break; }
        struct trace_row *r=&rows[n];
        int fields=sscanf(line,"%ld,%63[^,],%d,%ld,%u,%ld", &r->offset,r->ip,&r->port,&r->size,&r->fid,&r->slack);
        if ((fields!=5 && fields!=6) || r->slack<0 || (r->slack>0 && !dl_rows && !g_reno_mode) ||
            r->offset<0 || r->size<=0 || r->port<1 || r->port>65535 ||
            r->fid<1 || r->fid>65534 || used[r->fid] || (n && r->offset<rows[n-1].offset)) { bad=1; break; }
        used[r->fid]=1; n++;
    }
    fclose(f);
    if (bad || !n || start_ns <= timing_ns(CLOCK_REALTIME)) {
        fprintf(stderr,"Invalid/empty trace or start time is not in the future\n"); free(rows);return 1;
    }
    FILE *log=fopen(dispatch_path,"w");
    if (!log) { free(rows);return 1; }
    fprintf(log,"id,fid,scheduled_ns,dispatch_ns,lateness_us\n");
    /* Fix the wall-to-monotonic mapping once, avoiding later wall-clock steps. */
    long long base=timing_ns(CLOCK_MONOTONIC)+(start_ns-timing_ns(CLOCK_REALTIME));
    for (int i=0;i<n && !g_stop;i++) {
        long long due=base+(long long)rows[i].offset*1000;
        while (!g_stop && timing_ns(CLOCK_MONOTONIC)<due) {
            long long now=timing_ns(CLOCK_MONOTONIC);
            if (due-now>200000) {
                long long wake=due-100000;
                if (wake>now+10000000) wake=now+10000000;
                struct timespec ts={wake/1000000000LL,wake%1000000000LL};
                clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&ts,NULL);
            }
        }
        if (g_stop) { bad=1;break; }
        if (atomic_load(&g_live_flows)>=MAX_CONCURRENT) {
            fprintf(stderr,"Trace overload: concurrency limit reached; run invalid\n");bad=1;break;
        }
        long long actual=timing_ns(CLOCK_MONOTONIC);
        fprintf(log,"%d,%u,%lld,%lld,%.3f\n",i,rows[i].fid,start_ns+(long long)rows[i].offset*1000,
                start_ns+(actual-base),(actual-due)/1000.0);
        spawn_flow(rows[i].ip,rows[i].port,rows[i].size,DEFAULT_BID,rows[i].fid,
                   rows[i].slack>0?STRATEGY_DEADLINE:STRATEGY_SRPT,(long)((actual-base)/1000),i,rows[i].slack,(long)(due/1000));
    }
    if (g_stop) bad=1;
    fclose(log);free(rows);
    while (atomic_load(&g_live_flows)>0) usleep(1000);
    return bad;
}

// ── main ──────────────────────────────────────────────────────────────────

static void usage(const char *prog)
{
    fprintf(stderr,"Saved replay: --trace FILE --trace-start-ns UNIX_NS --dispatch-log FILE [--srpt-quantum BYTES] [--reno]\n");
    fprintf(stderr,
"Usage:\n"
"  %s --server  <port>\n"
"  %s --client  <dst_ip> <port> <size_bytes>  [options]\n"
"  %s --poisson <dst_ip> <port>               [options]  --cdf <file>\n"
"  %s --config  <flows.csv>                   [options]\n"
"\n"
"Options:\n"
"  --cdf    <file>   flow-size CDF file (size_bytes cumprob per line)\n"
"  --rate   <λ>      Poisson arrival rate in flows/s\n"
"  --load   <ρ>      target offered load 0.0-1.0 (needs --cdf; sets rate)\n"
"  --link   <bps>    link speed for --load (default 10e9)\n"
"  --total  <n>      stop after n flows (default: Ctrl-C)\n"
"  --dur    <s>      stop after s seconds\n"
"  --bid    <val>    static bid for STRATEGY_STATIC flows (default 500)\n"
"  --fid    <id>     explicit flowid [1-65534] (default: random per flow)\n"
"  --n      <cnt>    repeat --client flow n times\n"
"  --gap    <ms>     gap between --client flows\n"
"  --threads <N>     parallel data TCP sockets per flow (default 8)\n"
"                    All N share the same flowid; market_cc distributes cwnd.\n"
"  --deadline-table <CSV>  72 us remaining-service/extra-slack table (50 Gbps)\n"
"  --srpt            SRPT bid strategy (overridden by --pct-srpt / --pct-deadline)\n"
"  --seed   <s>      RNG seed\n"
"  --log    <file>   CSV log: id,fid,size,fct_us,arrive_us,win,lose\n"
"  --bwlog  <file>   CSV bandwidth time-series\n"
"  --bwint  <us>     bandwidth sampling interval in microseconds (default 10000)\n"
"\n"
"Strategy mix (Poisson mode; percentages must sum <= 100):\n"
"  --pct-srpt     <N>   %% of flows using SRPT bidding (default 100)\n"
"  --pct-deadline <N>   %% of flows using deadline bidding (default 0)\n"
"                       Remaining flows use static bid (--bid).\n"
"  --dl-min  <µs>       min deadline slack in µs (default 200)\n"
"  --dl-max  <µs>       max deadline slack in µs (default 1000)\n"
"  Deadline bid formula:\n"
"    initial:  bid = 999*(dl_max-slack)/range + 1   (tighter slack → higher bid)\n"
"    dynamic:  bid = 999*elapsed/initial_slack + 1  (ramps to 999 at deadline)\n",
        prog, prog, prog, prog);
}

static int prepare_fd_limit(void)
{
    struct rlimit lim;
    if (getrlimit(RLIMIT_NOFILE, &lim)) { perror("getrlimit NOFILE"); return -1; }
    rlim_t target = 65536;
    if (lim.rlim_cur < target) {
        if (lim.rlim_max < target) {
            fprintf(stderr, "Need at least 65536 open files; hard limit is %llu. Raise the limit before starting.\n", (unsigned long long)lim.rlim_max);
            return -1;
        }
        lim.rlim_cur = target;
        if (setrlimit(RLIMIT_NOFILE, &lim)) { perror("setrlimit NOFILE"); return -1; }
    }
    fprintf(stderr, "Open-file soft limit: %llu\n", (unsigned long long)lim.rlim_cur);
    return 0;
}

int main(int argc, char **argv)
{
    if(argc==2 && !strcmp(argv[1],"--version")){puts("dmart-flow-gen per-flow-poll-restored fd-limit-v1 baseline-cc-v1 srpt-table-v1 deadline72-v1 connections-ready-v1 srpt-dl-v1 data-debug-v1 active-cwnd-v1");return 0;}
    if(prepare_fd_limit())return 1;
    if (argc < 2) { usage(argv[0]); return 1; }

    // Server mode: no BPF needed
    if (strcmp(argv[1], "--server") == 0) {
        if (argc < 3) { usage(argv[0]); return 1; }
        return run_server(atoi(argv[2]));
    }

    // ── Parse options ─────────────────────────────────────────────────── //
    const char *opt_trace=NULL, *dispatch_path="dispatch.csv";
    long long trace_start_ns=0;
    int run_status=0;
    const char    *opt_cdf     = NULL;
    double         opt_rate    = 0.0;
    double         opt_load    = 0.0;
    double         opt_link    = DEFAULT_LINK_BPS;
    long           opt_total   = 0;
    double         opt_dur_s   = 0.0;
    uint32_t       opt_bid     = DEFAULT_BID;
    uint16_t       opt_fid     = 0;
    int            opt_n       = 1;
    int            opt_gap_ms  = 0;
    bid_strategy_t opt_strat   = STRATEGY_STATIC;
    const char    *opt_config  = NULL;
    const char *opt_srpt_table = NULL;
    const char *opt_deadline_table = NULL;
    const char    *opt_log     = NULL;
    const char    *opt_bwlog   = NULL;
    long           opt_bwint   = 10000; // µs

    for (int i = 1; i < argc; i++) {
#define NEXTARG (i+1 < argc ? argv[++i] : (fprintf(stderr,"missing arg\n"),exit(1),(char*)0))
        if (!strcmp(argv[i],"--trace")) opt_trace=NEXTARG;
        else if (!strcmp(argv[i],"--trace-start-ns")) trace_start_ns=atoll(NEXTARG);
        else if (!strcmp(argv[i],"--dispatch-log")) dispatch_path=NEXTARG;
        else if (!strcmp(argv[i],"--data-log-dir")) g_data_log_dir=NEXTARG;
        else if (!strcmp(argv[i],"--probe-log-dir")) g_probe_log_dir=NEXTARG;
        else if (!strcmp(argv[i],"--deadline-table")) opt_deadline_table=NEXTARG;
        else if (!strcmp(argv[i],"--srpt-table")) opt_srpt_table=NEXTARG;
        else if (!strcmp(argv[i],"--srpt-quantum")) { g_srpt_quantum=strtoul(NEXTARG,NULL,10); if (!g_srpt_quantum) return 1; }
        else if (!strcmp(argv[i],"--cdf"))    opt_cdf    = NEXTARG;
        else if (!strcmp(argv[i],"--rate"))   opt_rate   = atof(NEXTARG);
        else if (!strcmp(argv[i],"--load"))   opt_load   = atof(NEXTARG);
        else if (!strcmp(argv[i],"--link"))   opt_link   = atof(NEXTARG);
        else if (!strcmp(argv[i],"--total"))  opt_total  = atol(NEXTARG);
        else if (!strcmp(argv[i],"--dur"))    opt_dur_s  = atof(NEXTARG);
        else if (!strcmp(argv[i],"--bid"))    opt_bid    = (uint32_t)atol(NEXTARG);
        else if (!strcmp(argv[i],"--fid"))      opt_fid    = (uint16_t)atoi(NEXTARG);
        else if (!strcmp(argv[i],"--n"))      opt_n      = atoi(NEXTARG);
        else if (!strcmp(argv[i],"--gap"))    opt_gap_ms = atoi(NEXTARG);
        else if (!strcmp(argv[i],"--srpt"))        opt_strat  = STRATEGY_SRPT;
        else if (!strcmp(argv[i],"--config"))      opt_config = NEXTARG;
        else if (!strcmp(argv[i],"--log"))         opt_log    = NEXTARG;
        else if (!strcmp(argv[i],"--bwlog"))       opt_bwlog  = NEXTARG;
        else if (!strcmp(argv[i],"--start-file")) timing_start_file = NEXTARG;
        else if (!strcmp(argv[i],"--ready-file")) timing_ready_file = NEXTARG;
        else if (!strcmp(argv[i],"--timing-log")) timing_log_file = NEXTARG;
        else if (!strcmp(argv[i],"--bwint"))       opt_bwint  = atol(NEXTARG);
        else if (!strcmp(argv[i],"--seed"))        g_seed     = (unsigned long)atol(NEXTARG);
        else if (!strcmp(argv[i],"--reno")) {g_reno_mode=1;g_baseline_cc="reno";}
        else if (!strcmp(argv[i],"--cc") && i+1<argc) {
            g_baseline_cc=argv[++i];g_reno_mode=1;
            if(strcmp(g_baseline_cc,"reno")&&strcmp(g_baseline_cc,"cubic")&&strcmp(g_baseline_cc,"dctcp")){fprintf(stderr,"Unsupported baseline CC\n");return 1;}
        }
        else if (!strcmp(argv[i],"--threads"))      g_n_data_threads = atoi(NEXTARG);
        else if (!strcmp(argv[i],"--pct-srpt"))    g_pct_srpt     = atoi(NEXTARG);
        else if (!strcmp(argv[i],"--pct-deadline"))g_pct_deadline = atoi(NEXTARG);
        else if (!strcmp(argv[i],"--dl-min"))      g_dl_min_us    = atol(NEXTARG);
        else if (!strcmp(argv[i],"--dl-max"))      g_dl_max_us    = atol(NEXTARG);
#undef NEXTARG
    }

    if(opt_deadline_table && (g_reno_mode || load_deadline_table(opt_deadline_table)))return 1;
    if(opt_srpt_table && (g_reno_mode || load_srpt_table(opt_srpt_table))) {fprintf(stderr,"SRPT table requires DMart and valid CSV\n");return 1;}

    if (timing_start_file) {
        if (!timing_ready_file || !timing_log_file || strcmp(argv[1], "--client") || opt_n != 1 || opt_cdf || opt_config) {
            fprintf(stderr, "Timing barrier requires a single --client flow, --ready-file and --timing-log\n");
            return 1;
        }
        FILE *f = fopen(timing_log_file, "w");
        if (!f) { perror("timing log"); return 1; }
        fprintf(f, "flowid,target_ns,send_before_ns,send_after_ns,origin_wall_ns,mapping_bracket_ns,first_bytes\n");
        fclose(f);
    }
    if (!g_seed) g_seed = (unsigned long)time(NULL);
    srand48((long)g_seed);
    printf("RNG seed: %lu\n", g_seed);

    if (opt_log) {
        g_log_fp = fopen(opt_log, "a");
        if (!g_log_fp) { perror(opt_log); return 1; }
        fprintf(g_log_fp, "id,fid,size_bytes,fct_us,arrive_us,win_pkts,lose_pkts,error,start_ns,end_ns,ready_ns,deadline_ns\n");
    }

    if(g_data_log_dir){
        struct stat ds;
        if(stat(g_data_log_dir,&ds)||!S_ISDIR(ds.st_mode)){fprintf(stderr,"--data-log-dir must exist\n");return 1;}
    }
    if (g_probe_log_dir) {
        struct stat st;
        if (stat(g_probe_log_dir,&st) || !S_ISDIR(st.st_mode)) {
            fprintf(stderr,"--probe-log-dir must be an existing directory\n"); return 1;
        }
    }
    bw_log_init(opt_bwlog, opt_bwint);   // already in µs

    // ── Open BPF maps ─────────────────────────────────────────────────── //
    if (!g_reno_mode) {
        g_active_map_fd=bpf_obj_get("/sys/fs/bpf/bid/maps/flow_active_map");
        if(g_active_map_fd<0){fprintf(stderr,"Active-connection cwnd requires the updated bid_loader and BPF objects. Restart bid_loader before this run.\n");return 1;}
        g_tx_map_fd = bpf_obj_get(BID_TX_MAP_PATH);
        if (g_tx_map_fd < 0) {
            fprintf(stderr, "Cannot open %s: %s\n  (is bid_loader running?)\n",
                    BID_TX_MAP_PATH, strerror(errno));
            return 1;
        }
        g_result_map_fd = bpf_obj_get(BID_RESULT_MAP_PATH);
        if (g_result_map_fd < 0) {
            fprintf(stderr, "Cannot open %s: %s\n", BID_RESULT_MAP_PATH, strerror(errno));
            return 1;
        }
    } else {
        printf("[%s] BPF maps skipped; no probes or BID options.\n",g_baseline_cc);
    }

    signal(SIGINT,  handle_sig);
    signal(SIGTERM, handle_sig);

    // ── Poisson mode ──────────────────────────────────────────────────── //
    if (opt_trace) {
        run_status=run_trace(opt_trace,trace_start_ns,dispatch_path);
    } else if (strcmp(argv[1], "--poisson") == 0) {
        if (argc < 4) { usage(argv[0]); return 1; }
        const char *dst_ip = argv[2];
        int         port   = atoi(argv[3]);

        if (!opt_cdf) { fprintf(stderr, "--poisson requires --cdf\n"); return 1; }
        if (opt_rate <= 0 && opt_load <= 0) {
            fprintf(stderr, "--poisson requires --rate or --load\n"); return 1;
        }

        struct cdf_table cdf = {};
        if (cdf_load(opt_cdf, &cdf) != 0) return 1;

        // Derive rate from load if requested:  λ = ρ * C / (8 * E[S])
        double rate = opt_rate;
        if (opt_load > 0) {
            if (cdf.mean_bytes <= 0) {
                fprintf(stderr, "CDF mean is zero, cannot compute rate\n"); return 1;
            }
            rate = opt_load * opt_link / (8.0 * cdf.mean_bytes);
            printf("Computed rate: %.2f flows/s  (load=%.2f  link=%.0f bps  "
                   "mean=%.0f B)\n", rate, opt_load, opt_link, cdf.mean_bytes);
        }
        if (opt_rate > 0 && opt_load > 0)
            printf("Both --rate and --load given; using --rate=%.2f\n", rate);

        run_poisson(dst_ip, port, rate, &cdf,
                    opt_total, (long)(opt_dur_s * 1e6),
                    opt_bid, opt_strat);
        cdf_free(&cdf);

    // ── Static config / single-client mode ───────────────────────────── //
    } else {
        // Load flows
        static struct flow_cfg_entry cfg_arr[MAX_STATIC_FLOWS];
        int nflows = 0;

        if (opt_config) {
            nflows = load_config_csv(opt_config, cfg_arr, MAX_STATIC_FLOWS,
                                     opt_strat, opt_bid);
            if (nflows <= 0) return 1;
            printf("Loaded %d flows from %s\n", nflows, opt_config);

        } else if (strcmp(argv[1], "--client") == 0) {
            if (argc < 5) { usage(argv[0]); return 1; }
            if (opt_n > MAX_STATIC_FLOWS) opt_n = MAX_STATIC_FLOWS;
            nflows = opt_n;
            for (int i = 0; i < nflows; i++) {
                strncpy(cfg_arr[i].dst_ip, argv[2], 63);
                cfg_arr[i].port       = atoi(argv[3]);
                cfg_arr[i].size_bytes = atol(argv[4]);
                cfg_arr[i].bid        = opt_bid;
                cfg_arr[i].flowid     = opt_fid;
                cfg_arr[i].gap_ms     = (i == 0) ? 0 : opt_gap_ms;
                cfg_arr[i].strategy   = opt_strat;
            }
        } else { usage(argv[0]); return 1; }

        // Optional CDF override for sizes
        struct cdf_table cdf = {};
        int use_cdf = opt_cdf && cdf_load(opt_cdf, &cdf) == 0;

        long t0 = now_us();
        for (int i = 0; i < nflows && !g_stop; i++) {
            if (cfg_arr[i].gap_ms > 0)
                usleep((useconds_t)cfg_arr[i].gap_ms * 1000);
            long sz = cfg_arr[i].size_bytes;
            if (use_cdf) sz = cdf_sample(&cdf, drand48());

            while (atomic_load(&g_live_flows) >= MAX_CONCURRENT && !g_stop)
                usleep(100);

            spawn_flow(cfg_arr[i].dst_ip, cfg_arr[i].port, sz,
                       cfg_arr[i].bid, cfg_arr[i].flowid,
                       cfg_arr[i].strategy, now_us() - t0, i,
                       0 /* initial_slack_us: static config flows have no deadline */,0);
        }
        if (use_cdf) cdf_free(&cdf);

        while (atomic_load(&g_live_flows) > 0) usleep(10000);
    }

    print_summary();
    bw_flush();

    if (g_log_fp) fclose(g_log_fp);
    for(int i=0;i<g_nres;i++)if(g_results[i].error)run_status=1;
    free(g_results);
    if (!g_reno_mode) {
        close(g_active_map_fd);
        close(g_tx_map_fd);
        close(g_result_map_fd);
    }
    return run_status;
}
