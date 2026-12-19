// SPDX-License-Identifier: GPL-2.0
//
// market_cc.bpf.c  –  BPF struct_ops TCP congestion control for Market TCP
//
// Requires: Linux >= 5.13 (BPF struct_ops TCP CC)
//
// ── Design ───────────────────────────────────────────────────────────────────
//
//   bid_sockops processes each incoming ACK, computes the correct per-socket
//   CWND (= agg_cwnd / n_threads) and stores it in sk_cc_map (sk_storage).
//
//   This program reads sk_cc_map[sk] and applies the stored cwnd.  No cookie
//   lookup is needed.  This is necessary because bpf_get_socket_cookie is
//   NOT in the allowed helper set for BPF_PROG_TYPE_STRUCT_OPS on this
//   kernel (tcp_ca_get_func_proto does not include it).
//
//   sk_storage entries are automatically freed when the socket closes, so
//   there is no separate cleanup step needed here.
//
// ── CWND levels ──────────────────────────────────────────────────────────────
//   bid_sockops writes per_socket_cwnd = CWND_WIN/N (winner) or 1 (loser).
//   Until the first ACK arrives, market_init seeds the entry with CWND_WIN
//   so new connections start optimistic (same as ns-3 design).

// vmlinux.h generated from the running kernel BTF — see Makefile.ebpf.
// Do NOT include <linux/bpf.h> or <linux/tcp.h> alongside vmlinux.h;
// vmlinux.h already defines all kernel types and re-including would conflict.
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "bid_common.h"

// ── CWND tuning ───────────────────────────────────────────────────────────────
//
// Like all kernel CC modules, market_cc leaves pacing entirely to the kernel.
// The FQ qdisc computes each socket's pacing rate as 2×cwnd×MSS/srtt on every
// ACK.  Because n_threads cancels in the sum, the TOTAL pacing budget depends
// only on MARKET_CWND_WIN (n_threads needs no adjustment):
//
//   total_pacing [B/s] = n × (2 × CWND_WIN/n × MSS/RTT) = CWND_WIN×2×MSS/RTT
//
// Required CWND_WIN to saturate a link.  The binding constraint is the BDP
// (total in-flight bytes), shared across all n_threads sockets:
//
//   CWND_WIN ≥ link_bps × RTT_s / (8 × MSS)     ← /8: bits → bytes
//
// Testbed runs MTU 1500 → MSS ≈ 1448 B (NOT jumbo 8960!):
//    50 Gbps / 45 µs / 1448 B MSS  →  min ≈ 194  →  use  512 (~2.6× headroom)
//   100 Gbps / 45 µs / 1448 B MSS  →  min ≈ 389  →  use 1024 (~2.6× headroom)
//
// (Old value 64 assumed 8960 B MSS and capped aggregate throughput at
//  ~16 Gbps with 1500-byte MTU: 64 × 1448 B / 45 µs ≈ 16.5 Gbps.)
// The headroom also covers queueing-inflated RTT: at 512, throughput stays
// ≥ 50 Gbps up to ~118 µs effective RTT.
#define MARKET_CWND_WIN          512   /* 50 Gbps at MTU 1500, ≤ ~118 µs RTT */
#define MARKET_CWND_LOSE           1
#define TCP_INFINITE_SSTHRESH    0x7fffffff
#define TCP_CONG_NON_RESTRICTED  0x1

// ── Shared sk_storage map ─────────────────────────────────────────────────
//
// bid_sockops writes sk_cc_map[sk].per_socket_cwnd after each ACK.
// bid_loader reuses this map's fd in both objects so they share the same
// kernel map instance.

struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u16);
    __type(value,       struct flow_state_val);
    __uint(max_entries, 32768);
} flow_state_map SEC(".maps");

/* Userspace owns the number of data connections not yet fully ACKed.
 * Separate from auction feedback so probe updates cannot overwrite it. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __type(key, __u16);
    __type(value, __u32);
    __uint(max_entries, 32768);
} flow_active_map SEC(".maps");


struct {
    __uint(type,      BPF_MAP_TYPE_SK_STORAGE);
    __uint(map_flags, BPF_F_NO_PREALLOC);
    __type(key,   int);
    __type(value, struct market_sk_state);
} market_sk_map SEC(".maps");

// ── Helpers ───────────────────────────────────────────────────────────────

static __always_inline struct tcp_sock *my_tcp_sk(const struct sock *sk)
{ return (struct tcp_sock *)sk; }

static __always_inline void market_apply(struct sock *sk)
{
    struct tcp_sock *tp = my_tcp_sk(sk);

    struct market_sk_state *ms =
        bpf_sk_storage_get(&market_sk_map, sk, NULL, 0);

    /* Unknown/unregistered sockets: stay permissive so plain traffic
     * does not get stuck at cwnd=1. */
    __u32 cwnd = MARKET_CWND_WIN;

    if (ms) {
        /* Probe socket: always 1 packet in flight. */
        if (ms->is_probe) {
            cwnd = MARKET_CWND_LOSE;
        } else {
            __u16 fid = ms->flowid;
            struct flow_state_val *fsv =
                bpf_map_lookup_elem(&flow_state_map, &fid);

            int is_win = (fsv && (fsv->last_flag & AUC_FLAG_WIN)) ? 1 : 0;
            __u32 *active=bpf_map_lookup_elem(&flow_active_map,&fid);
            __u32 n=market_window_divisor(ms->n_threads,active ? *active : 0);

            cwnd = is_win ? (MARKET_CWND_WIN / n) : MARKET_CWND_LOSE;
            if (cwnd == 0)
                cwnd = 1;
        }
    }

    tp->snd_cwnd = cwnd;
    // Set ssthresh = cwnd so the kernel treats the socket as being in
    // congestion avoidance (not slow-start).  This matters for the FQ pacing
    // rate formula: with ssthresh = cwnd, both branches give rate × cwnd,
    // and there is no phantom "we are still ramping up" overhead.
    tp->snd_ssthresh = cwnd ? cwnd : 1;
}

// ── struct_ops callbacks ──────────────────────────────────────────────────

SEC("struct_ops/market_init")
void BPF_PROG(market_init, struct sock *sk)
{
    struct tcp_sock *tp = my_tcp_sk(sk);

    /* Start permissively; market_apply() will clamp registered sockets
     * based on market_sk_map + flow_state_map. */
    tp->snd_cwnd     = MARKET_CWND_WIN;
    tp->snd_ssthresh = MARKET_CWND_WIN;
}

SEC("struct_ops/market_ssthresh")
__u32 BPF_PROG(market_ssthresh, struct sock *sk)
{ return TCP_INFINITE_SSTHRESH; }

SEC("struct_ops/market_cong_avoid")
void BPF_PROG(market_cong_avoid, struct sock *sk, __u32 ack, __u32 acked)
{ market_apply(sk); }

SEC("struct_ops/market_pkts_acked")
void BPF_PROG(market_pkts_acked, struct sock *sk, const struct ack_sample *sample)
{ market_apply(sk); }

SEC("struct_ops/market_undo_cwnd")
__u32 BPF_PROG(market_undo_cwnd, struct sock *sk)
{ return my_tcp_sk(sk)->snd_cwnd; }

SEC(".struct_ops")
struct tcp_congestion_ops market_cc = {
    .init       = (void *)market_init,
    .ssthresh   = (void *)market_ssthresh,
    .cong_avoid = (void *)market_cong_avoid,
    .pkts_acked = (void *)market_pkts_acked,
    .undo_cwnd  = (void *)market_undo_cwnd,
    .name       = MARKET_CC_ALGNAME,
    .flags      = TCP_CONG_NON_RESTRICTED,
};

char LICENSE[] SEC("license") = "GPL";
