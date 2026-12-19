/* SPDX-License-Identifier: GPL-2.0
 *
 * bid_common.h — shared constants and struct definitions for the Market TCP
 *                eBPF programs (bid_sockops.bpf.c, market_cc.bpf.c) and
 *                userspace tools (flow_gen.c).
 *
 * ── TCP BID option layout (12 bytes, kind = 9) ───────────────────────────
 *
 *   off  field        size  description
 *   ──────────────────────────────────────────────────────────────────────
 *    0   kind          1    = TCPOPT_BID (9)
 *    1   length        1    = 12
 *    2   bid[3]        4    sender's current bid (u32 big-endian)
 *    6   datareq       2    payment echoed by switch (u16 big-endian)
 *    8   flowid        2    per-flow identifier (u16 big-endian, < 32768)
 *   10   auctionflag   1    [3:0] flags  [7:4] grey_hop (set by sender)
 *   11   hop_data      1    [3:0] curr_hop (switch-incremented) [7:4] lose_hop
 *
 * auctionflag flags [3:0]:
 *   bit 0  AUC_FLAG_WIN   set by switch → this flow won the last auction
 *   bit 3  AUC_FLAG_USH   set by sender → ultra-short (near completion)
 *
 * ── Multi-thread (parallel TCP) design ───────────────────────────────────
 *
 * A single logical flow uses N_THREADS_PER_FLOW TCP sockets in parallel.
 * All sockets share the same flowid, bid, and auctionflag so the switch
 * treats them as one flow.
 *
 * Aggregate cwnd = CWND_WIN or CWND_LOSE for the whole flow.
 * Per-socket cwnd = max(1, agg_cwnd / n_threads).
 *
 * For LOSE, pacing is additionally throttled to PACING_RATE_LOSE_BPS so
 * that each socket sends at ~1 MSS per 10 RTTs rather than 1 MSS per RTT,
 * reducing loser bandwidth to < 0.2 % of line rate.
 *
 * flow_state_map[flowid] holds the current aggregate cwnd.  It is updated
 * by bid_sockops on every echoed ACK and read by market_cc on every ACK.
 * bid_tx_map[cookie] holds per-socket state including n_threads.
 */

#ifndef _BID_COMMON_H
#define _BID_COMMON_H

/* Kernel-visible TCP CC name for BPF struct_ops (market_cc.bpf.c .name and
 * flow_gen setsockopt TCP_CONGESTION).  If a dead loader leaves a name
 * registered (EEXIST), bump this string and rebuild — no reboot required. */
#define MARKET_CC_ALGNAME     "dmart_cc"
#define MARKET_CC_ALGNAME_LEN (sizeof(MARKET_CC_ALGNAME) - 1u)

/* ── Option byte offsets ─────────────────────────────────────────────────── */
#define BID_OPT_OFF_KIND      0
#define BID_OPT_OFF_LEN       1
#define BID_OPT_OFF_BID       2
#define BID_OPT_OFF_DATAREQ   6
#define BID_OPT_OFF_FLOWID    8
#define BID_OPT_OFF_FLAG     10
#define BID_OPT_OFF_HOPDATA  11

#define TCPOPT_BID    9
#define TCPOLEN_BID  12

/* ── auctionflag bit masks ────────────────────────────────────────────────── */
#define AUC_FLAG_WIN   0x01  /* set by switch   → this flow won the last epoch  */
#define AUC_FLAG_PROBE 0x02  /* set by sender   → this is a probe packet        */
#define AUC_FLAG_ACK   0x04  /* set by receiver → this is a pure ACK (no data).
                              *   Switch parser reads this bit; if set, the
                              *   entire auction pipeline is bypassed and the
                              *   BID option is forwarded untouched.  Replaces
                              *   the previously unused bit-2 slot.            */
#define AUC_FLAG_USH   0x08  /* set by sender   → ultra-short (near completion) */

#define AUC_GREY_HOP_ENCODE(gh)   (((gh) & 0x0f) << 4)
#define AUC_GREY_HOP_DECODE(flag) (((flag) >> 4) & 0x0f)
#define HOPDATA_CURR(hd)          ((hd) & 0x0f)
#define HOPDATA_LOSE(hd)          (((hd) >> 4) & 0x0f)
#define HOPDATA_PACK(c, l)        (((__u8)(l) << 4) | ((__u8)(c) & 0x0f))

/* ── Pacing rates (bytes/sec) — PROBE socket only ────────────────────────
 *
 * Data sockets do NOT have explicit pacing set.  Like standard kernel CC
 * modules (CUBIC, Reno), market_cc leaves data-socket pacing to the kernel:
 * the FQ qdisc computes pacing = 2×cwnd×MSS/srtt automatically.  CWND_WIN
 * is set large enough that this natural pacing always covers the link rate
 * regardless of thread count (see tuning comment in market_cc.bpf.c).
 *
 * PACING_WIN_PER_THREAD applies ONLY to the probe socket (which sends 1 byte
 * per RTT and needs a pacing floor so FQ does not over-delay its tiny frames).
 * Adjust to link_bw_bps / (8 × N_THREADS_PER_FLOW)  [/8: bits→bytes].
 *
 * For  50 Gbps / 8 threads = 50e9/(8×8)  =  781 250 000 B/s  (fits in u32)
 * For 100 Gbps / 8 threads = 100e9/(8×8) = 1 562 500 000 B/s (fits in u32) */
#define PACING_WIN_PER_THREAD    781250000U   /*  6.25 Gbps  (50G / 8)       */
#define PACING_LOSE_PER_THREAD     3000000U   /*  3 MB/s  (~1 MSS per 10 RTT) */

/* ── Shared BPF map value types ──────────────────────────────────────────── */

/* Written by bid_sockops on every sender ACK; read by market_cc.            */
struct bid_result_val {
    __u32 win_pkts;
    __u32 lose_pkts;
    __u8  last_flag;
    __u8  _pad[3];
    __u16 last_datareq;
    __u8  last_grey_hop;
    __u8  _pad2;
};

/* Per-socket TX state written by flow_gen (userspace), read by bid_sockops. */
struct bid_tx_val {
    __u32 bid;        /* current bid; flow_gen updates this as bytes decrease */
    __u16 flowid;     /* shared across all N_THREADS_PER_FLOW sockets         */
    __u8  enabled;    /* 1 = insert BID option on outgoing data segments      */
    __u8  ush;        /* 1 = set USH flag (flow near completion)              */
    __u8  n_threads;  /* total sockets sharing this flowid (for cwnd split)   */
    __u8  is_probe;   /* 1 = always set PROBE flag; socket is a probe sender  */
    __u8  _pad[2];
};

/* Per-socket probe timer: last time the PROBE flag was stamped.
 * Used by bid_sockops to rate-limit probes to roughly one per RTT.          */
struct probe_state_val {
    __u64 last_probe_ns;  /* CLOCK_MONOTONIC nanoseconds of last PROBE stamp  */
};

/* Per-flow aggregate state; keyed by flowid (u16).
 * Updated by bid_sockops when it sees WIN/LOSE on any socket of the flow.
 * Read by market_cc to compute the per-socket cwnd share.                   */
struct flow_state_val {
    __u32 agg_cwnd;    /* CWND_WIN or CWND_LOSE for the whole flow            */
    __u8  last_flag;   /* AUC_FLAG_WIN or 0                                   */
    __u8  _pad[3];
};

/* Per-socket CC state written by bid_sockops and read by market_cc.
 * Lives in a BPF_MAP_TYPE_SK_STORAGE map (sk_cc_map) so it is automatically
 * freed when the socket closes and requires no cookie-based lookup.
 * bid_sockops writes this on every ACK; market_cc reads it in cong_avoid.   */
struct sk_cc_val {
    __u32 per_socket_cwnd;  /* pre-computed cwnd for this socket = agg/N      */
};

/* Ring-buffer event emitted per probe ACK for offline analysis.             */
struct bid_event {
    __u64 ts_ns;
    __u64 cookie;
    __u8  bid_opt[TCPOLEN_BID];
    /* Kernel EWMA-smoothed RTT for the probe socket, in microseconds.
     * Computed as skops->srtt_us >> 3 (kernel stores srtt_us in 1/8-µs
     * units internally; >>3 converts to actual µs).  Only valid for probe
     * events; replaces the old _pad_align[4] slot — same struct size.      */
    __u32 rtt_us;
    __u64 rate_bps;
};

struct market_sk_state {
    __u16 flowid;
    __u8  n_threads;
    __u8  is_probe;   /* 1 = probe socket, 0 = data socket */
};

/* A stale/missing count must never grant more than the original split.
 * Userspace initializes the count before any sockets start. */
static __inline __u32 market_window_divisor(__u32 original, __u32 active)
{
    if (!original) original=1;
    return active>0 && active<=original ? active : original;
}

#endif /* _BID_COMMON_H */

