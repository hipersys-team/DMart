// SPDX-License-Identifier: GPL-2.0
//
// bid_sockops.bpf.c  –  Market TCP BID option + flow-level rate control
//
// Requires: Linux >= 5.10 (HDR_OPT callbacks), >= 5.13 (TCP_BPF_SNDCWND_CLAMP)
// Attach:   BPF_CGROUP_SOCK_OPS on cgroup v2 root (both sender and receiver hosts)
//
// ── Roles ────────────────────────────────────────────────────────────────
//   SENDER   cookie present in bid_tx_map (written by flow_gen)
//   RECEIVER cookie absent  from bid_tx_map
//
// ── Packet flow ──────────────────────────────────────────────────────────
//   Sender  →[DATA, BID opt: bid, flag=(grey_hop<<4)|ush, hop_data=0]→ Switch
//   Switch  → sets WIN bit in auctionflag, updates hop_data, datareq  → Rcvr
//   Receiver→[ACK, BID opt echoed verbatim from last received DATA]   → Snd
//   Sender  ← reads WIN/LOSE, updates grey_hop + flow_state_map       ←
//
// ── Probe vs Data sockets ─────────────────────────────────────────────────
//   Each logical flow has ONE probe socket (is_probe=1) and N data sockets.
//   • Probe: always sends 1-byte segments with AUC_FLAG_PROBE, cwnd pinned to 1.
//     Probe ACKs are the SOLE authority: PARSE_HDR writes flow_state_map[flowid].
//   • Data: carries BID option on every segment for switch queue classification,
//     but NEVER sets AUC_FLAG_PROBE (does not update curr_max on the switch).
//     PARSE_HDR reads flow_state_map written by the probe; data ACKs' echoed
//     flags are used only for grey_hop (queue assignment), not rate control.
//   WIN : data sockets send at line rate (cwnd=CWND_WIN/N, pacing=high).
//   LOSE: data sockets throttled to ~3 MB/s (keeps TCP alive so they wake up
//         immediately when probe next wins).  Probe keeps sending 1/RTT always.

// vmlinux.h replaces all <linux/*.h> kernel headers. It is generated from
// the running kernel's BTF with:
//   bpftool btf dump file /sys/kernel/btf/vmlinux format c > vmlinux.h
// This avoids any dependency on the distro's linux-headers package version.
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_endian.h>
#include "bid_common.h"

// ── UAPI constants absent from vmlinux.h BTF ─────────────────────────────
// vmlinux.h captures kernel-internal types; macros and some UAPI enums are
// NOT in BTF. Values from include/uapi/linux/bpf.h (Linux 5.10+, verified 6.5).

// bpf_sock_ops_cb_flags bitmask (argument to bpf_sock_ops_cb_flags_set):
//   WRITE_HDR_OPT_CB_FLAG  (1<<6) — enables BOTH HDR_OPT_LEN_CB and
//                                    WRITE_HDR_OPT_CB; no separate LEN flag.
//   PARSE_UNKNOWN_HDR_OPT_CB_FLAG (1<<5) — enables PARSE_HDR_OPT_CB for
//                                    options the kernel doesn't recognise.
//   STATE_CB_FLAG (1<<2) — enables STATE_CB on every TCP state change.
#ifndef BPF_SOCK_OPS_STATE_CB_FLAG
#define BPF_SOCK_OPS_STATE_CB_FLAG                  (1<<2)
#endif
#ifndef BPF_SOCK_OPS_PARSE_UNKNOWN_HDR_OPT_CB_FLAG
#define BPF_SOCK_OPS_PARSE_UNKNOWN_HDR_OPT_CB_FLAG (1<<5)
#endif
#ifndef BPF_SOCK_OPS_WRITE_HDR_OPT_CB_FLAG
#define BPF_SOCK_OPS_WRITE_HDR_OPT_CB_FLAG         (1<<6)
#endif
// PARSE_ALL fires for every TCP option (known + unknown).
// More reliable than PARSE_UNKNOWN for custom option kinds on some kernels.
#ifndef BPF_SOCK_OPS_PARSE_ALL_HDR_OPT_CB_FLAG
#define BPF_SOCK_OPS_PARSE_ALL_HDR_OPT_CB_FLAG     (1<<7)
#endif
// BPF_TCP_CLOSE: new_state value in STATE_CB args[1] when socket closes.
#ifndef BPF_TCP_CLOSE
#define BPF_TCP_CLOSE 7
#endif
// Standard TCP option kinds (from <linux/tcp.h>, not in vmlinux.h BTF).
#ifndef TCPOPT_EOL
#define TCPOPT_EOL  0
#endif
#ifndef TCPOPT_NOP
#define TCPOPT_NOP  1
#endif
// SOL_SOCKET / SO_MAX_PACING_RATE: userspace ABI, not in BTF.
#ifndef SOL_SOCKET
#define SOL_SOCKET         1
#endif
#ifndef SO_MAX_PACING_RATE
#define SO_MAX_PACING_RATE 47
#endif

#define TCP_FLAG_PSH  0x08

/* Aggregate cwnd levels (segments).  market_cc divides by n_threads.
 * Must match MARKET_CWND_WIN / MARKET_CWND_LOSE in market_cc.bpf.c.
 * See tuning comment there: CWND_WIN ≥ link_bps × RTT / (8 × MSS).
 * 512 covers 50 Gbps at MTU 1500 (MSS 1448) up to ~118 µs effective RTT.   */
#define CWND_WIN   512
#define CWND_LOSE    1

// ── BPF maps ──────────────────────────────────────────────────────────────

struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);               /* SO_COOKIE                   */
    __type(value,       struct bid_tx_val);
    __uint(max_entries, 65536);
} bid_tx_map SEC(".maps");

struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);
    __type(value,       struct bid_result_val);
    __uint(max_entries, 65536);
} bid_result_map SEC(".maps");

/* Per-flow aggregate state (shared across all sockets of a flow).           */
struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u16);               /* flowid                      */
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


/* per-socket grey_hop: cookie → u8 (0-15).  Reset to 0 on WIN.             */
struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);
    __type(value,       __u8);
    __uint(max_entries, 65536);
} grey_hop_map SEC(".maps");

/* per-socket probe timer: cookie → struct probe_state_val.
 * WRITE_HDR_OPT_CB uses this to stamp at most one PROBE flag per RTT.
 * Probe sockets (is_probe=1) bypass the timer and always set PROBE.         */
struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);
    __type(value,       struct probe_state_val);
    __uint(max_entries, 65536);
} probe_state_map SEC(".maps");

/* Receiver stores last seen data-pkt option here for ACK echo.              */
struct bid_rx_val {
    __u32 bid;
    __u16 datareq;
    __u16 flowid;
    __u8  flag;
    __u8  hop_data;
    __u8  valid;
    __u8  _pad;
};
struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);
    __type(value,       struct bid_rx_val);
    __uint(max_entries, 65536);
} bid_rx_map SEC(".maps");

struct {
    __uint(type,        BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 8 * 1024 * 1024);
} bid_event_rb SEC(".maps");

/* Per-socket CC state shared with market_cc via sk_storage.
 * bid_sockops writes per_socket_cwnd here after each ACK so market_cc
 * can apply the correct cwnd without needing bpf_get_socket_cookie
 * (which is not an allowed helper in struct_ops TCP CA programs).           */
struct {
    __uint(type,      BPF_MAP_TYPE_SK_STORAGE);
    __uint(map_flags, BPF_F_NO_PREALLOC);
    __type(key,   int);
    __type(value, struct sk_cc_val);
} sk_cc_map SEC(".maps");

struct {
    __uint(type,      BPF_MAP_TYPE_SK_STORAGE);
    __uint(map_flags, BPF_F_NO_PREALLOC);
    __type(key,   int);
    __type(value, struct market_sk_state);
} market_sk_map SEC(".maps");

struct bid_bw_state { __u64 ts_ns; __u32 snd_una; __u32 _pad; };
struct {
    __uint(type,        BPF_MAP_TYPE_HASH);
    __type(key,         __u64);
    __type(value,       struct bid_bw_state);
    __uint(max_entries, 65536);
} bid_bw_state_map SEC(".maps");

// ── Helper ────────────────────────────────────────────────────────────────

static __always_inline void store_bid_opt(struct bpf_sock_ops *skops,
                                          __u32 bid, __u16 datareq, __u16 fid,
                                          __u8 flag, __u8 hop_data)
{
    __u8 opt[TCPOLEN_BID];
    opt[BID_OPT_OFF_KIND]        = TCPOPT_BID;
    opt[BID_OPT_OFF_LEN]         = TCPOLEN_BID;
    opt[BID_OPT_OFF_BID    ]     = (bid >> 24) & 0xff;
    opt[BID_OPT_OFF_BID + 1]     = (bid >> 16) & 0xff;
    opt[BID_OPT_OFF_BID + 2]     = (bid >>  8) & 0xff;
    opt[BID_OPT_OFF_BID + 3]     =  bid        & 0xff;
    opt[BID_OPT_OFF_DATAREQ    ] = (datareq >> 8) & 0xff;
    opt[BID_OPT_OFF_DATAREQ + 1] = datareq & 0xff;
    opt[BID_OPT_OFF_FLOWID    ]  = (fid >> 8) & 0xff;
    opt[BID_OPT_OFF_FLOWID + 1]  =  fid       & 0xff;
    opt[BID_OPT_OFF_FLAG]        = flag;
    opt[BID_OPT_OFF_HOPDATA]     = hop_data;
    bpf_store_hdr_opt(skops, opt, sizeof(opt), 0);
}

// ── sock_ops handler ──────────────────────────────────────────────────────

SEC("sockops")
int bid_sock_ops(struct bpf_sock_ops *skops)
{
    __u64 cookie;

    switch (skops->op) {

    case BPF_SOCK_OPS_TCP_CONNECT_CB:
        // Called just before the SYN is composed on an active connection.
        // Enabling WRITE_HDR_OPT_CB_FLAG here causes HDR_OPT_LEN_CB and
        // WRITE_HDR_OPT_CB to fire for the SYN packet itself, so the BID
        // option is stamped on the very first packet of the flow.
        // PARSE flags are also set so the SYN-ACK can be inspected.
        {
            int ret = bpf_sock_ops_cb_flags_set(skops,
                skops->bpf_sock_ops_cb_flags
                | BPF_SOCK_OPS_WRITE_HDR_OPT_CB_FLAG
                | BPF_SOCK_OPS_PARSE_UNKNOWN_HDR_OPT_CB_FLAG
                | BPF_SOCK_OPS_STATE_CB_FLAG);
            bpf_printk("bid: CONNECT op=%d flags_ret=%d\n", skops->op, ret);
	    cookie = bpf_get_socket_cookie(skops);
	    struct bid_tx_val *tx = bpf_map_lookup_elem(&bid_tx_map, &cookie);
	    if (tx && tx->enabled) {
	        struct bpf_sock *sk = skops->sk;
	        if (sk) {
	            struct market_sk_state init = {
	                .flowid    = tx->flowid,
	                .n_threads = tx->n_threads ? tx->n_threads : 1,
	                .is_probe  = tx->is_probe ? 1 : 0,
	            };
	            bpf_sk_storage_get(&market_sk_map, sk, &init,
	                               BPF_SK_STORAGE_GET_F_CREATE);
	        }
	    }
        }
        break;

    case BPF_SOCK_OPS_ACTIVE_ESTABLISHED_CB:
    case BPF_SOCK_OPS_PASSIVE_ESTABLISHED_CB:
        // Keep flags set through ESTABLISHED in case the TCP_CONNECT_CB
        // path cleared them (some kernel versions reset cb_flags on handshake).
        {
            int ret = bpf_sock_ops_cb_flags_set(skops,
                skops->bpf_sock_ops_cb_flags
                | BPF_SOCK_OPS_WRITE_HDR_OPT_CB_FLAG
                | BPF_SOCK_OPS_PARSE_UNKNOWN_HDR_OPT_CB_FLAG
                | BPF_SOCK_OPS_STATE_CB_FLAG);
            bpf_printk("bid: ESTAB op=%d flags_ret=%d\n", skops->op, ret);
	    cookie = bpf_get_socket_cookie(skops);
	    struct bid_tx_val *tx = bpf_map_lookup_elem(&bid_tx_map, &cookie);
	    if (tx && tx->enabled) {
	        struct bpf_sock *sk = skops->sk;
	        if (sk) {
	            struct market_sk_state init = {
	                .flowid    = tx->flowid,
	                .n_threads = tx->n_threads ? tx->n_threads : 1,
	                .is_probe  = tx->is_probe ? 1 : 0,
	            };
	            bpf_sk_storage_get(&market_sk_map, sk, &init,
	                               BPF_SK_STORAGE_GET_F_CREATE);
	        }

	        // No explicit SO_MAX_PACING_RATE manipulation here.
	        // Like all standard kernel CC modules (CUBIC, Reno, BBR), we leave
	        // pacing entirely to the kernel.  The FQ qdisc computes each socket's
	        // pacing rate as  2 × cwnd × MSS / srtt  automatically on every ACK.
	        // market_cc sets a large enough CWND_WIN so that this natural pacing
	        // budget always exceeds the link rate — for ANY thread count — because:
	        //
	        //   total_pacing = n × (2 × CWND_WIN/n × MSS/RTT) = CWND_WIN×2×MSS/RTT
	        //
	        // CWND_WIN is therefore the single tuning knob independent of n_threads.
	    }
        }
        break;

    case BPF_SOCK_OPS_HDR_OPT_LEN_CB: {
        cookie = bpf_get_socket_cookie(skops);
        struct bid_tx_val *tx = bpf_map_lookup_elem(&bid_tx_map, &cookie);

        /* Sender side: only probe sockets carry BID option. */
        if (tx && tx->enabled && tx->is_probe) {
            bpf_reserve_hdr_opt(skops, TCPOLEN_BID, 0);
            break;
        }

        /* Receiver side: reserve for ACK echo only if cached probe option exists. */
        struct bid_rx_val *rx = bpf_map_lookup_elem(&bid_rx_map, &cookie);
        if (rx && rx->valid)
            bpf_reserve_hdr_opt(skops, TCPOLEN_BID, 0);
        break;
    }

    case BPF_SOCK_OPS_WRITE_HDR_OPT_CB: {
        cookie = bpf_get_socket_cookie(skops);
        struct bid_tx_val *tx = bpf_map_lookup_elem(&bid_tx_map, &cookie);

        if (tx && tx->enabled) {
    	    /* Data sockets carry no BID option on the wire. */
    	    if (!tx->is_probe)
    	        break;

    	    /* Probe sockets still carry the BID option. */
    	    __u8 grey_hop = 0;
    	    __u8 *gh = bpf_map_lookup_elem(&grey_hop_map, &cookie);
    	    if (gh) grey_hop = *gh;

    	    __u8 flag = AUC_GREY_HOP_ENCODE(grey_hop);
    	    if (tx->ush)
    	        flag |= AUC_FLAG_USH;

    	    /* Sender always submits WIN=1; switch is the authority. */
    	    flag |= AUC_FLAG_WIN;
    	    flag |= AUC_FLAG_PROBE;

    	    store_bid_opt(skops, tx->bid, 0, tx->flowid, flag, 0);
	
        } else {
            // ── RECEIVER: echo the cached BID option in this ACK ─────────
            // Set AUC_FLAG_ACK (bit 2) so the switch parser can identify
            // this as a pure ACK and bypass the auction pipeline entirely,
            // leaving the BID option contents untouched.
            struct bid_rx_val *rx = bpf_map_lookup_elem(&bid_rx_map, &cookie);
            if (rx && rx->valid)
                store_bid_opt(skops, rx->bid, rx->datareq, rx->flowid,
                              rx->flag | AUC_FLAG_ACK, rx->hop_data);
        }
        break;
    }

    case BPF_SOCK_OPS_PARSE_HDR_OPT_CB: {
        cookie = bpf_get_socket_cookie(skops);

        /* bpf_load_hdr_opt() returns -EINVAL on Linux 6.5 because the
         * internal bpf_sock_ops_kern->skb field is not populated in the
         * PARSE_ALL code path.  Parse TCP options directly from skb_data
         * instead.  skb_data points to the start of the TCP header here.
         */
        const void *data     = skops->skb_data;
        const void *data_end = skops->skb_data_end;

        /* Need at least the fixed 20-byte TCP header. */
        if (data + 20 > data_end)
            break;

        const __u8 *hdr = (const __u8 *)data;
        /* TCP data offset: high nibble of byte 12, in 32-bit words → *4 */
        __u32 hdrlen = ((__u32)(hdr[12] >> 4)) << 2;
        if (hdrlen < 20 || hdrlen > 60)
            break;
        /* NOTE: do NOT add "if (data + hdrlen > data_end) break" here.
         * If we did, clang would deduce that the per-iteration
         * "(p + 2) > data_end" checks are always false (because
         * off < hdrlen and data+hdrlen ≤ data_end already imply
         * data+off+2 ≤ data_end) and silently remove them.  The BPF
         * verifier then rejects the program because it never saw the
         * explicit bounds checks it needs to validate packet accesses.
         * We rely solely on the per-iteration data_end checks below. */

        /* Walk TCP options looking for kind == TCPOPT_BID.
         *
         * Verifier rules for PTR_TO_PACKET access with runtime offsets:
         *  • off &= 0x3F at loop start tells the verifier off ≤ 63 so it
         *    can bound pointer arithmetic.  Real values are always ≤ 60.
         *  • Declare ONE pointer p = hdr + off per iteration and use p[0]
         *    / p[1] from that single register.  Never recompute hdr+(off+k)
         *    from the scalar off — that creates a fresh id with r=0.
         */
        __u8  opt[TCPOLEN_BID] = {};
        int   found = 0;
        __u32 off   = 20;   /* TCP options start at byte 20 */

#pragma unroll
        for (int _i = 0; _i < 20; _i++) {
            /* Clamp off so the verifier tracks a bounded range. */
            off &= 0x3F;

            /* Need at least kind + len (2 bytes). */
            if (off + 2 > hdrlen) break;

            /* Single pointer for this option; bounds-check 2 bytes up front
             * so that p[0] and p[1] are both valid accesses. */
            const __u8 *p = hdr + off;
            if ((const void *)(p + 2) > data_end) break;

            __u8 kind = p[0];
            __u8 olen = p[1];   /* same pointer p — no new id, no r=0 reset */

            if (kind == TCPOPT_EOL) break;
            if (kind == TCPOPT_NOP) { off++; continue; }

            if (olen < 2 || off + olen > hdrlen) break;

            if (kind == TCPOPT_BID && olen == TCPOLEN_BID) {
                if ((const void *)(p + TCPOLEN_BID) <= data_end) {
                    __builtin_memcpy(opt, p, TCPOLEN_BID);
                    found = 1;
                }
                break;
            }
            off += olen;
        }

        bpf_printk("bid: PARSE_HDR cookie=%llu found=%d fl=0x%02x\n",
                   cookie, found, found ? (__u32)opt[BID_OPT_OFF_FLAG] : 0U);
        if (!found)
            break;

        __u8 flag     = opt[BID_OPT_OFF_FLAG];
        __u8 hop_data = opt[BID_OPT_OFF_HOPDATA];

        struct bid_tx_val *tx = bpf_map_lookup_elem(&bid_tx_map, &cookie);
        if (tx && tx->enabled) {
            // ── SENDER: reading the echoed ACK ───────────────────────────
            //
            // Design: PROBE is the sole authority on WIN/LOSE state for the
            // flow.  Data socket ACKs carry an echoed BID option (the switch
            // stamped it) but we ONLY use it to refresh the data socket's own
            // cwnd/pacing from flow_state_map written by the probe.  Grey-hop,
            // bw-state, ring-buffer events, and bid_result_map counters are
            // probe-only: data socket ACK options are otherwise ignored.

            // IMPORTANT: load skops->sk into a local variable ONCE before the
            // null-check — see comment in original code for the verifier reason.
            __u16 flowid = tx->flowid;

            if (tx->is_probe) {
                // ── PROBE: authoritative source of WIN/LOSE ──────────────

                // 1. Grey-hop update (probe only).
                __u8 lose_hop = HOPDATA_LOSE(hop_data);
                __u8 new_gh   = (flag & AUC_FLAG_WIN) ? 0 : lose_hop;
                bpf_map_update_elem(&grey_hop_map, &cookie, &new_gh, BPF_ANY);

                // 2. Write flow_state_map so data sockets can follow.
                int is_win = (flag & AUC_FLAG_WIN) ? 1 : 0;
                {
                    struct flow_state_val fsv = {};
                    fsv.agg_cwnd  = is_win ? CWND_WIN : CWND_LOSE;
                    fsv.last_flag = flag;
                    bpf_map_update_elem(&flow_state_map, &flowid, &fsv, BPF_ANY);
                }

                // 3. Probe cwnd = 1 always (one probe per RTT).
                {
                    struct bpf_sock *sk = skops->sk;
                    if (sk) {
                        struct sk_cc_val *ccv = bpf_sk_storage_get(
                            &sk_cc_map, sk, NULL, BPF_SK_STORAGE_GET_F_CREATE);
                        if (ccv)
                            ccv->per_socket_cwnd = 1;
                    }
                }
                // NOTE: no SO_MAX_PACING_RATE here (or anywhere).  Rate
                // control is cwnd-only; pacing is left entirely to the TCP
                // stack.  The probe is naturally clocked to ~1 pkt/RTT by
                // its pinned cwnd=1.

                // 4. Throughput estimate (probe only — 1-byte segments, so
                //    rate is tiny, but useful for debug).
                __u64 now_ns   = bpf_ktime_get_ns();
                __u32 una      = skops->snd_una;
                __u64 rate_bps = 0;
                {
                    struct bid_bw_state *bst =
                        bpf_map_lookup_elem(&bid_bw_state_map, &cookie);
                    if (bst) {
                        __u32 dseq = una - bst->snd_una;
                        __u64 dt   = now_ns - bst->ts_ns;
                        if (dt > 0 && dseq > 0 && dseq < 0x80000000u)
                            rate_bps = (__u64)dseq * 8000000000ULL / dt;
                    }
                    struct bid_bw_state bnew = {};
                    bnew.ts_ns   = now_ns;
                    bnew.snd_una = una;
                    bpf_map_update_elem(&bid_bw_state_map, &cookie, &bnew, BPF_ANY);
                }

                // 5. Ring-buffer event (probe only).
                // srtt_us is the kernel's internally-scaled smoothed RTT.
                // The kernel stores it as rtt_us * 8 (1/8-µs precision for
                // the EWMA update); >>3 converts back to actual microseconds.
                {
                    struct bid_event *ev =
                        bpf_ringbuf_reserve(&bid_event_rb, sizeof(*ev), 0);
                    if (ev) {
                        ev->ts_ns    = now_ns;
                        ev->cookie   = cookie;
                        __builtin_memcpy(ev->bid_opt, opt, TCPOLEN_BID);
                        ev->rtt_us   = skops->srtt_us >> 3;
                        ev->rate_bps = rate_bps;
                        bpf_ringbuf_submit(ev, 0);
                    }
                }

                // 6. bid_result_map counters (probe only — authoritative).
                {
                    struct bid_result_val *res =
                        bpf_map_lookup_elem(&bid_result_map, &cookie);
                    if (res) {
                        res->last_datareq  = ((__u16)opt[BID_OPT_OFF_DATAREQ] << 8)
                                           | (__u16)opt[BID_OPT_OFF_DATAREQ + 1];
                        res->last_grey_hop = new_gh;
                        if (is_win) __sync_fetch_and_add(&res->win_pkts,  1);
                        else        __sync_fetch_and_add(&res->lose_pkts, 1);
                        res->last_flag = flag;
                    }
                }

            } else {
                /* DATA socket: no action on ACK parse.
                 * Probe ACKs are the sole authority and data sockets now
                 * refresh their own cwnd/pacing in WRITE_HDR_OPT_CB by
                 * reading flow_state_map before each outgoing send. */
            }

        } else {
            // ── RECEIVER: cache ONLY probe packets for ACK echo ─────────
            // Data packets must not overwrite bid_rx_map anymore.
            if (!(flag & AUC_FLAG_PROBE))
                break;

            __u32 bid     = ((__u32)opt[BID_OPT_OFF_BID    ] << 24)
                          | ((__u32)opt[BID_OPT_OFF_BID + 1] << 16)
                          | ((__u32)opt[BID_OPT_OFF_BID + 2] <<  8)
                          |  (__u32)opt[BID_OPT_OFF_BID + 3];
            __u16 datareq = ((__u16)opt[BID_OPT_OFF_DATAREQ    ] << 8)
                          |  (__u16)opt[BID_OPT_OFF_DATAREQ + 1];
            __u16 flowid  = ((__u16)opt[BID_OPT_OFF_FLOWID    ] << 8)
                          |  (__u16)opt[BID_OPT_OFF_FLOWID + 1];

            struct bid_rx_val rx = {};
            rx.bid      = bid;
            rx.datareq  = datareq;
            rx.flowid   = flowid;
            rx.flag     = flag;
            rx.hop_data = hop_data;
            rx.valid    = 1;
            bpf_map_update_elem(&bid_rx_map, &cookie, &rx, BPF_ANY);
        }
        break;
    }

    case BPF_SOCK_OPS_STATE_CB:
        // args[1] = new TCP state. Clean up per-socket maps on socket close.
        // BPF_SOCK_OPS_TCP_CLOSE_CB does not exist in the kernel UAPI.
        if (skops->args[1] != BPF_TCP_CLOSE)
            break;
        cookie = bpf_get_socket_cookie(skops);
        bpf_map_delete_elem(&bid_tx_map,       &cookie);
        bpf_map_delete_elem(&bid_rx_map,       &cookie);
        bpf_map_delete_elem(&grey_hop_map,     &cookie);
        bpf_map_delete_elem(&probe_state_map,  &cookie);
        bpf_map_delete_elem(&bid_bw_state_map, &cookie);
        // bid_result_map / flow_state_map: kept; flow_gen deletes after reading stats.
        break;

    }
    return 1;
}

char LICENSE[] SEC("license") = "GPL";


