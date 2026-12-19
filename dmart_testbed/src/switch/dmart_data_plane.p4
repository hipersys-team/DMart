/*******************************************************************************
 * pfc_market_simple.p4  —  Per-port market TCP auction, Tofino TNA
 *
 * Implements market-queue-disc-without-overcomm.cc (m_oversub=1) with two
 * explicit modifications requested by the user:
 *   1. Probe restriction removed: ALL non-ACK WIN=1 BID packets register bids.
 *   2. No grey-hop logic.
 *
 * WIN=1 path (arena, ns3 line 234: auction_flags > 0):
 *   • Update curr_max bid/fid (running top-1).
 *   • Update curr_sec bid (running top-2 / payment reference).
 *   • Compare pkt.fid == reg_max_fid → winner/loser.
 *   • Winner: WIN=1 in output, datareq = reg_sec (2nd price), queue 4.
 *   • Loser:  WIN=0 in output, datareq = reg_max_bid (price to beat), queue 0.
 *
 * WIN=0 path (ns3 else branch, line 407):
 *   • No curr register updates.
 *   • Read reg_max_bid → set datareq (price info for sender).
 *   • Leave WIN=0.  Queue 0.
 *
 * Epoch (~205 µs, per egress port):
 *   • On expiry: curr_bid/fid/sec → reg_max_bid/fid/sec.  Curr registers reset.
 *   • Advanced ONLY by BID packets (do_market=1).  Data/ACK packets must not
 *     flip the epoch: a bid-less flip resets curr to bid=0/fid=0, and if no
 *     probe lands within that epoch the next flip commits reg_max_fid=0 —
 *     an empty auction in which every flow loses (observed as a two-sender
 *     collapse to cwnd=1).
 *
 * ── Design principle: no bit-slice or concatenation anywhere ─────────────────
 * Previous versions used a packed 32-bit field (bid ++ fid) as the SALU input.
 * This caused two compiler errors:
 *   a) "Assignment source cannot be evaluated in the parser: &"
 *      (bitwise-AND in parser state assignment is unsupported)
 *   b) "Extraction source ... is out of state's input buffer"
 *      (bid at bytes 4–5, fid at bytes 8–9 of BID option are not contiguous;
 *       the parser cannot form a 32-bit container from non-contiguous bytes)
 * Fix: use SEPARATE 16-bit registers for bid and fid.  Every SALU now receives
 * a single clean 16-bit (or 32-bit for epoch_ts) PHV field.
 *
 * ── BID TCP option (kind=9, 12 bytes) ──────────────────────────────────────
 *   [0]    kind         = 9
 *   [1]    length       = 12
 *   [2..5] bid          u32 — low 16 bits used as bid16
 *   [6..7] datareq      u16 — payment written by switch
 *   [8..9] flowid       u16
 *   [10]   auctionflag  bit0=WIN, bit1=PROBE, bit2=ACK(bypass), bit3=USH
 *   [11]   hop_data     (not modified)
 *
 * ── Registers (bit<9> index = egress port, 512 entries each) ───────────────
 *   reg_epoch_ts   bit<32>  us timestamp of last epoch flip
 *   reg_curr_bid   bit<16>  running top-1 bid
 *   reg_curr_fid   bit<16>  fid of running top-1 bidder
 *   reg_curr_sec   bit<16>  running top-2 bid (payment reference)
 *   reg_max_bid    bit<16>  committed top-1 bid
 *   reg_max_fid    bit<16>  committed winner fid
 *   reg_sec        bit<16>  committed top-2 bid (VCG payment for winner)
 *
 * ── Stage layout ─────────────────────────────────────────────────────────────
 *   0  forward         set egress port  (named to match with_pfc_mart.py)
 *   1  tbl_epoch       reg_epoch_ts  → epoch_expired          (BID pkts)
 *   2  tbl_curr_bid    reg_curr_bid  → old_curr_bid           (BID pkts)
 *   3  tbl_diff_top2   PHV: diff = pkt_bid16 − old_curr_bid   (BID pkts)
 *   4  tbl_stage4_phv  PHV: top2_cand, bid_changed from diff sign (BID pkts)
 *   5  tbl_curr_fid    reg_curr_fid  → old_curr_fid           (BID pkts)
 *   6  tbl_curr_sec    reg_curr_sec  → old_curr_sec           (BID pkts)
 *   7  tbl_max_bid     reg_max_bid   → reg_max_bid_val        (BID pkts)
 *   8  tbl_max_fid     reg_max_fid   → reg_max_fid_val        (BID pkts)
 *   9  tbl_sec         reg_sec → reg_sec_val                  (BID pkts)
 *      tbl_fid_sub     PHV: fid_sub = pkt_fid16 − reg_max_fid_val (WIN=1 BID pkts)
 *  10  tbl_set_flags   key on fid_sub; write datareq, WIN/LOSE, queue (BID pkts)
 *
 *   Stages 1-9 run ONLY for BID packets (do_market=1) so the packet that
 *   flips the epoch always carries a real bid — an epoch can never commit
 *   an empty auction (reg_max_fid=0, nobody wins).  Epochs advance on
 *   probe arrivals (~1/RTT per active flow), never on data/ACK packets.
 *   WIN=0 packets skip tbl_fid_sub, so fid_sub keeps its parser-init value
 *   of 0xFFFF and they always land on mark_loser in tbl_set_flags.
 *
 * ── Control-plane entries required ──────────────────────────────────────────
 *   tbl_forward:   populate per topology.
 *   tbl_set_flags: add ONE entry: fid_sub=0 → mark_winner().
 *                  (tbl_classify was removed; fid==winner is the only const.)
 *   set_flags: add ONE entry: fid_sub=0 → mark_winner().
 *   All other tables use const entries or const default_action.
 ******************************************************************************/

#if __TARGET_TOFINO__ == 2
#include <t2na.p4>
#else
#include <tna.p4>
#endif

// ============================================================
// Constants
// ============================================================

const bit<16> ETHER_TYPE_IPV4 = 0x0800;
const bit<8>  IP_PROTO_TCP    = 6;

const bit<8>  TCPOPT_EOL       = 0;
const bit<8>  TCPOPT_NOP       = 1;
const bit<8>  TCPOPT_TIMESTAMP = 8;
const bit<8>  TCPOPT_BID       = 9;

const bit<8>  AUC_WIN = 0x01;
const bit<8>  AUC_ACK = 0x04;

// Epoch length in units of 1.024 µs: pkt_ts32 = ingress_mac_tstamp >> 10,
// so 200 units ≈ 205 µs of real time.  For an ~80 µs epoch use 78.
// Only BID packets (probes) advance the epoch, so every contending flow
// should land >= 1 probe per epoch (~2×RTT) for timely auction turnover.
const bit<32> EPOCH_US = 200;

// Loopback cable pair used by the emulated topology (with_pfc_mart.py):
//   hosts → egress 172 → cable → ingress 140 → receiver ports  (forward)
//   hosts → egress 140 → cable → ingress 172 → sender ports    (reverse)
// A packet ingressing on either of these ports is on its SECOND pipeline
// pass.  The auction must NOT run on the second pass: it would re-auction
// the probe at the receiver port index where it is the only bidder, always
// winning and OVERWRITING the WIN/LOSE verdict and payment computed at the
// real shared bottleneck (egress 172) on the first pass.
const bit<9> LOOPBACK_PORT_A = 172;
const bit<9> LOOPBACK_PORT_B = 140;

// ============================================================
// Headers
// ============================================================

header ethernet_h {
    bit<48> dst_addr;
    bit<48> src_addr;
    bit<16> ether_type;
}

header ipv4_h {
    bit<4>  version;
    bit<4>  ihl;
    bit<8>  diffserv;
    bit<16> total_len;
    bit<16> identification;
    bit<3>  flags;
    bit<13> frag_offset;
    bit<8>  ttl;
    bit<8>  protocol;
    bit<16> hdr_checksum;
    bit<32> src_addr;
    bit<32> dst_addr;
}

header tcp_h {
    bit<16> src_port;
    bit<16> dst_port;
    bit<32> seq_no;
    bit<32> ack_no;
    bit<4>  data_offset;
    bit<4>  res;
    bit<8>  flags;
    bit<16> window;
    bit<16> checksum;
    bit<16> urgent_ptr;
}

// 12-byte BID option split into five headers so each mutable field gets its
// own PHV container.  Wire: kind(1)+len(1)+bid(4)+datareq(2)+flowid(2)+flag(1)+hop(1)
header tcp_bid_w0_h { bit<8> kind; bit<8> length; bit<32> bid; }
header tcp_bid_w1_h { bit<16> datareq; }
header tcp_bid_w2_h { bit<16> flowid; }
header tcp_bid_w3_h {
    bit<4> pad_hi;
    bit<1> ush;
    bit<1> ack;
    bit<1> probe;
    bit<1> win;
}
header tcp_bid_w4_h { bit<8> hop_data; }

// Two fixed NOP slots (not a header stack — stack + split headers causes
// a deparser ICE in this SDE build).
header tcp_opt_nop0_h { bit<8> kind; }
header tcp_opt_nop1_h { bit<8> kind; }

header tcp_opt_ts_h {
    bit<8>  kind;
    bit<8>  length;
    bit<32> tsval;
    bit<32> tsecr;
}

struct header_t {
    ethernet_h     ethernet;
    ipv4_h         ipv4;
    tcp_h          tcp;
    tcp_opt_nop0_h tcp_opt_nop0;
    tcp_opt_nop1_h tcp_opt_nop1;
    tcp_opt_ts_h   tcp_opt_ts;
    tcp_bid_w0_h   tcp_bid_w0;
    tcp_bid_w1_h   tcp_bid_w1;
    tcp_bid_w2_h   tcp_bid_w2;
    tcp_bid_w3_h   tcp_bid_w3;
    tcp_bid_w4_h   tcp_bid_w4;
}

// ============================================================
// Metadata
// ============================================================

struct metadata_t {
    // ── Packet fields (set in parser) ────────────────────────
    bit<16> pkt_bid16;    // (bit<16>) tcp_bid_w0.bid
    bit<16> pkt_fid16;    // tcp_bid_w2.flowid
    bit<32> pkt_ts32;     // (bit<32>) ingress_mac_tstamp
    bit<16> ipv4_hlen_bytes;
    bit<16> tcp_len16;    // IPv4 total length - IPv4 header length

    // pkt_auc_win: WIN bit (bit 0) from the incoming BID flag byte.
    bit<1>  pkt_auc_win;
    bit<1>  do_market;    // 1 for all non-ACK BID packets
    bit<1>  pkt_is_probe;

    // ── SALU outputs ─────────────────────────────────────────
    bit<8>  epoch_expired;   // from reg_epoch_ts   (stage 1)
    bit<16> old_curr_bid;    // from reg_curr_bid   (stage 2)
    bit<16> old_curr_fid;    // from reg_curr_fid   (stage 5)
    bit<16> old_curr_sec;    // from reg_curr_sec   (stage 6)
    bit<16> reg_max_bid_val; // from reg_max_bid    (stage 7)
    bit<16> reg_max_fid_val; // from reg_max_fid    (stage 8)
    bit<16> reg_sec_val;     // from reg_sec        (stage 9)

    // ── Intermediate PHV ─────────────────────────────────────
    bit<16> diff_top2;   // pkt_bid16 − old_curr_bid  (stage 3)
    bit<16> top2_cand;   // second-place bid candidate (stage 4)
    // bid_changed: 8w1 if pkt_bid16 >= old_curr_bid (pkt displaced top-1).
    // Used to gate reg_curr_fid update at stage 5.
    bit<8>  bid_changed;

    // ── Incremental TCP checksum fields ──────────────────────────
    // Saved in the parser BEFORE the control block modifies the BID option.
    // Used in the deparser to apply RFC 1624 incremental checksum correction.

    // fid_sub = pkt_fid16 − reg_max_fid_val (stage 9, WIN=1 only).
    // Initialised to 0xFFFF so WIN=0 packets (which skip tbl_fid_sub) always
    // hit mark_loser in tbl_set_flags (fid_sub==0 is the winner sentinel).
    bit<16> fid_sub;
}

struct egress_metadata_t { }

// ============================================================
// Ingress Parser
// ============================================================

parser SwitchIngressParser(
        packet_in pkt,
        out header_t hdr,
        out metadata_t ig_md,
        out ingress_intrinsic_metadata_t ig_intr_md) {

    state start {
        pkt.extract(ig_intr_md);
        pkt.advance(64);

        ig_md.pkt_ts32 = (bit<32>)(ig_intr_md.ingress_mac_tstamp >> 10);

        // Fields written in conditional parser states are NOT initialised here.
        // A prior full-container write followed by a sub-field write in a
        // conditional state causes "clear-on-write" errors in the Tofino parser.
        // These fields are only read inside the do_market gate so they have
        // defined values whenever consumed.
        ig_md.pkt_bid16   = 0;
        ig_md.pkt_fid16   = 0;
        ig_md.pkt_auc_win = 1w0;
        ig_md.do_market   = 1w0;
        ig_md.ipv4_hlen_bytes = 0;
        ig_md.tcp_len16 = 0;
        ig_md.pkt_is_probe = 1w0;

        ig_md.epoch_expired   = 0;
        ig_md.old_curr_bid    = 0;
        ig_md.old_curr_fid    = 0;
        ig_md.old_curr_sec    = 0;
        ig_md.reg_max_bid_val = 0;
        ig_md.reg_max_fid_val = 0;
        ig_md.reg_sec_val     = 0;
        ig_md.diff_top2   = 0;
        ig_md.top2_cand   = 0;
        ig_md.bid_changed = 0;
        // 0xFFFF: WIN=0 packets skip tbl_fid_sub → always land on mark_loser.
        ig_md.fid_sub     = 16w0xFFFF;
        // Checksum residual fields — only written in parse_bid_extract_fields.

        transition parse_ethernet;
    }

    state parse_ethernet {
        pkt.extract(hdr.ethernet);
        transition select(hdr.ethernet.ether_type) {
            ETHER_TYPE_IPV4 : parse_ipv4;
            default         : accept;
        }
    }

    state parse_ipv4 {
        pkt.extract(hdr.ipv4);
        transition select(hdr.ipv4.protocol) {
            IP_PROTO_TCP : parse_tcp;
            default      : accept;
        }
    }

    state parse_tcp {
        pkt.extract(hdr.tcp);
        transition select(hdr.tcp.data_offset) {
            4w5     : accept;
            default : parse_tcp_opts;
        }
    }

    state parse_tcp_opts {
        transition select(pkt.lookahead<bit<8>>()) {
            TCPOPT_EOL       : accept;
            TCPOPT_NOP       : parse_tcp_nop0;
            TCPOPT_TIMESTAMP : parse_tcp_timestamp;
            TCPOPT_BID       : parse_tcp_bid_opt;
            default          : accept;
        }
    }

    // Fixed NOP state machine: parser position tracks which slot is next.
    // isValid() on un-extracted header causes "Use of uninitialized parser value".
    state parse_tcp_nop0 {
        pkt.extract(hdr.tcp_opt_nop0);
        transition parse_tcp_opts_nop1;
    }
    state parse_tcp_opts_nop1 {
        transition select(pkt.lookahead<bit<8>>()) {
            TCPOPT_EOL       : accept;
            TCPOPT_NOP       : parse_tcp_nop1;
            TCPOPT_TIMESTAMP : parse_tcp_timestamp;
            TCPOPT_BID       : parse_tcp_bid_opt;
            default          : accept;
        }
    }
    state parse_tcp_nop1 {
        pkt.extract(hdr.tcp_opt_nop1);
        transition parse_tcp_opts_nop1;
    }
    state parse_tcp_timestamp {
        pkt.extract(hdr.tcp_opt_ts);
        transition parse_tcp_opts;
    }

    state parse_tcp_bid_opt {
        pkt.extract(hdr.tcp_bid_w0);
        pkt.extract(hdr.tcp_bid_w1);
        pkt.extract(hdr.tcp_bid_w2);
        pkt.extract(hdr.tcp_bid_w3);
        pkt.extract(hdr.tcp_bid_w4);
        // AUC_ACK (bit 2): pure ACK — forward untouched.
        transition select(hdr.tcp_bid_w3.ack) {
            1w1 : accept;
            1w0 : parse_bid_extract_fields;
        }
    }

    // Extract bid16 and fid16 as SIMPLE field-to-field copies from the
    // already-extracted BID header words.  All five words were extracted in
    // parse_tcp_bid_opt (same state) so they are in the 32-byte input buffer.
    // NO concat (++) and NO & operator: both are unsupported in parser
    // state assignments on this SDE build.
    state parse_bid_extract_fields {
        ig_md.pkt_bid16 = (bit<16>)hdr.tcp_bid_w0.bid;  // truncate to low 16 bits
        ig_md.pkt_fid16 = hdr.tcp_bid_w2.flowid;
        ig_md.do_market = 1w1;

        transition select(hdr.tcp_bid_w3.probe) {
            1w1 : parse_bid_set_probe;
            1w0 : parse_bid_check_win;
        }
    }

    state parse_bid_set_win {
        ig_md.pkt_auc_win = 1w1;
        transition accept;
    }

    state parse_bid_set_probe {
        ig_md.pkt_is_probe = 1w1;
        transition parse_bid_check_win;
    }
    
    state parse_bid_check_win {
        transition select(hdr.tcp_bid_w3.win) {
            1w1 : parse_bid_set_win;
            1w0 : accept;
        }
    }
}

// ============================================================
// Ingress Deparser
// RFC 1624 incremental TCP checksum update:
//   HC' = ~(~HC + ~m + m')
// where HC  = original checksum,
//       m   = old values of the two modified BID fields (datareq, auctionflag),
//       m'  = new values written by mark_winner / mark_loser.
//
// Only applied when do_market != 0 (BID option was extracted and processed).
// For AUC_ACK packets and non-BID packets, the checksum is not touched.
// ============================================================

control SwitchIngressDeparser(
        packet_out pkt,
        inout header_t hdr,
        in metadata_t ig_md,
        in ingress_intrinsic_metadata_for_deparser_t ig_dprsr_md) {

    Checksum() tcp_csum;

    apply {
        /* Recompute TCP checksum ONLY for probe packets.
         * Probe bit is AUC_FLAG_PROBE = 0x02, i.e. bit[1].
         * Use the header bit directly in the deparser guard, not ig_md.
         */
        if (hdr.tcp_bid_w3.probe == 1w1) {
            hdr.tcp.checksum = tcp_csum.update({
                hdr.ipv4.src_addr,
                hdr.ipv4.dst_addr,
                8w0,
                hdr.ipv4.protocol,
                ig_md.tcp_len16,

                hdr.tcp.src_port,
                hdr.tcp.dst_port,
                hdr.tcp.seq_no,
                hdr.tcp.ack_no,
                hdr.tcp.data_offset,
                hdr.tcp.res,
                hdr.tcp.flags,
                hdr.tcp.window,
                16w0,
                hdr.tcp.urgent_ptr,

                hdr.tcp_opt_nop0,
                hdr.tcp_opt_nop1,
                hdr.tcp_opt_ts,
                hdr.tcp_bid_w0,
                hdr.tcp_bid_w1,
                hdr.tcp_bid_w2,
                hdr.tcp_bid_w3,
                hdr.tcp_bid_w4
            });
        }

        pkt.emit(hdr.ethernet);
        pkt.emit(hdr.ipv4);
        pkt.emit(hdr.tcp);
        pkt.emit(hdr.tcp_opt_nop0);
        pkt.emit(hdr.tcp_opt_nop1);
        pkt.emit(hdr.tcp_opt_ts);
        pkt.emit(hdr.tcp_bid_w0);
        pkt.emit(hdr.tcp_bid_w1);
        pkt.emit(hdr.tcp_bid_w2);
        pkt.emit(hdr.tcp_bid_w3);
        pkt.emit(hdr.tcp_bid_w4);
    }
}


// ============================================================
// Ingress Control
// ============================================================

control SwitchIngress(
        inout header_t hdr,
        inout metadata_t ig_md,
        in ingress_intrinsic_metadata_t ig_intr_md,
        in ingress_intrinsic_metadata_from_parser_t ig_intr_prsr_md,
        inout ingress_intrinsic_metadata_for_deparser_t ig_intr_dprsr_md,
        inout ingress_intrinsic_metadata_for_tm_t ig_tm_md) {

    // ── Debug counters (replaces tcp_all_cnt / bid_parsed_cnt from pfc_setup2.p4)
    Counter<bit<32>, bit<1>>(1, CounterType_t.PACKETS) tcp_all_cnt;
    Counter<bit<32>, bit<1>>(1, CounterType_t.PACKETS) bid_parsed_cnt;

    // ── Stage 0: forwarding ───────────────────────────────────────────────────
    // Must run before any SALU stage — all SALUs index by ucast_egress_port.
    action hit(bit<9> port) { ig_tm_md.ucast_egress_port = port; }
    action drop_pkt()       { ig_intr_dprsr_md.drop_ctl = 3w1; }

    // Named 'forward' with action 'hit' to match with_pfc_mart.py unchanged.
    @stage(0)
    table forward {
        key = {
            hdr.ethernet.dst_addr   : exact;
            ig_intr_md.ingress_port : exact;
        }
        actions = { hit; drop_pkt; }
        const default_action = drop_pkt;
        size = 1024;
    }

    // ── Stage 1: epoch timer ─────────────────────────────────────────────────
    // PHV input: pkt_ts32 (bit<32>, single container).  No slices in apply().
    // Runs only for BID packets (do_market=1), so the packet that flips the
    // epoch always carries a real bid.  The commit tables (stages 2-9) run
    // on the same packet, so a flip always commits consistent curr→max
    // values and the committed winner fid is never 0.
    Register<bit<32>, bit<9>>(512) reg_epoch_ts;

    RegisterAction<bit<32>, bit<9>, bit<8>>(reg_epoch_ts) ra_epoch = {
        void apply(inout bit<32> s, out bit<8> expired) {
            if (ig_md.pkt_ts32 - s > EPOCH_US) {
                s       = ig_md.pkt_ts32;
                expired = 8w1;
            } else {
                expired = 8w0;
            }
        }
    };

    action do_epoch() {
        ig_md.epoch_expired = ra_epoch.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(1)
    table tbl_epoch {
        actions              = { do_epoch; }
        const default_action = do_epoch;
        size = 1;
    }

    // ── Stage 2: running top-1 bid ───────────────────────────────────────────
    // PHV input: pkt_bid16 (bit<16>, single container).
    // Non-epoch: running max (strict less-than); output old bid for top-2 calc.
    // Epoch:     flush old bid (committed to reg_max_bid at stage 7), reset.
    Register<bit<16>, bit<9>>(512) reg_curr_bid;

    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_bid) ra_ne_curr_bid = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            if (s < ig_md.pkt_bid16) { s = ig_md.pkt_bid16; }
        }
    };
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_bid) ra_epoch_curr_bid = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            s = ig_md.pkt_bid16;
        }
    };

    action do_ne_curr_bid() {
        ig_md.old_curr_bid = ra_ne_curr_bid.execute(ig_tm_md.ucast_egress_port);
    }
    action do_epoch_curr_bid() {
        ig_md.old_curr_bid = ra_epoch_curr_bid.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(2)
    table tbl_curr_bid {
        key     = { ig_md.epoch_expired : exact; }
        actions = { do_ne_curr_bid; do_epoch_curr_bid; NoAction; }
        const entries = {
            8w0 : do_ne_curr_bid();
            8w1 : do_epoch_curr_bid();
        }
        const default_action = NoAction;
        size = 2;
    }

    // ── Stage 3: PHV — compute diff_top2 ─────────────────────────────────────
    // diff_top2 = pkt_bid16 − old_curr_bid.
    //   bit15=0: pkt_bid16 ≥ old_curr_bid  → pkt displaced top-1
    //   bit15=1: pkt_bid16 <  old_curr_bid → pkt lost
    // Both operands are plain bit<16> PHV fields — no slice needed.
    action compute_diff_top2() {
        ig_md.diff_top2 = ig_md.pkt_bid16 - ig_md.old_curr_bid;
    }
    @stage(3)
    table tbl_diff_top2 {
        actions              = { compute_diff_top2; }
        const default_action = compute_diff_top2;
        size = 1;
    }

    // ── Stage 4: PHV — top2_cand + bid_changed ───────────────────────────────
    // Single table sets both derived fields from the sign bit of diff_top2.
    // MUST be a separate stage from tbl_curr_fid (stage 5): bid_changed is the
    // PHV input for the fid SALU dispatch — intra-stage dependency if combined.
    //
    // Key: ternary on the full 16-bit diff_top2 with mask 0x8000.
    //   bf-p4c does not support bit-slice keys (e.g. diff_top2[15:15] : exact);
    //   it emits a substitution warning and replaces the key with the full field,
    //   breaking the const entries (1w0/1w1 get zero-extended to 16w0/16w1).
    //   Using ternary + explicit mask avoids the substitution entirely.
    action pkt_wins_top1() {
        ig_md.top2_cand   = ig_md.old_curr_bid;  // displaced bid is 2nd place
        ig_md.bid_changed = 8w1;
    }
    action pkt_loses_top1() {
        ig_md.top2_cand   = ig_md.pkt_bid16;     // pkt bid is 2nd candidate
        ig_md.bid_changed = 8w0;
    }
    @stage(4)
    table tbl_stage4_phv {
        key     = { ig_md.diff_top2 : ternary; }
        actions = { pkt_wins_top1; pkt_loses_top1; }
        const entries = {
            // bit15=1 → negative (2's complement) → pkt bid < old bid → lost
            (16w0x8000 &&& 16w0x8000) : pkt_loses_top1();
            // bit15=0 → non-negative → pkt bid ≥ old bid → won top-1
            (16w0x0000 &&& 16w0x8000) : pkt_wins_top1();
        }
        const default_action = pkt_loses_top1;
        size = 2;
    }

    // ── Stage 5: running top-1 fid ───────────────────────────────────────────
    // PHV input: pkt_fid16 (bit<16>).
    // Fid tracks which flow has the current max bid; it must update when the bid
    // does (bid_changed=1) and on epoch flush.  Table dispatches on both flags.
    Register<bit<16>, bit<9>>(512) reg_curr_fid;

    // Epoch: flush old fid (needed by reg_max_fid commit at stage 8), reset.
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_fid) ra_epoch_curr_fid = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            s = ig_md.pkt_fid16;
        }
    };
    // Non-epoch + bid updated: write new fid.
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_fid) ra_ne_update_curr_fid = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            s = ig_md.pkt_fid16;
        }
    };
    // Non-epoch + bid NOT updated: read only (output current fid for classification later).
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_fid) ra_ne_read_curr_fid = {
        void apply(inout bit<16> s, out bit<16> val) {
            val = s;
        }
    };

    action do_epoch_curr_fid() {
        ig_md.old_curr_fid = ra_epoch_curr_fid.execute(ig_tm_md.ucast_egress_port);
    }
    action do_ne_update_curr_fid() {
        ig_md.old_curr_fid = ra_ne_update_curr_fid.execute(ig_tm_md.ucast_egress_port);
    }
    action do_ne_read_curr_fid() {
        ig_md.old_curr_fid = ra_ne_read_curr_fid.execute(ig_tm_md.ucast_egress_port);
    }

    @stage(5)
    table tbl_curr_fid {
        key = {
            ig_md.epoch_expired : exact;
            ig_md.bid_changed   : exact;
        }
        actions = { do_epoch_curr_fid; do_ne_update_curr_fid; do_ne_read_curr_fid; NoAction; }
        const entries = {
            (8w1, 8w0) : do_epoch_curr_fid();
            (8w1, 8w1) : do_epoch_curr_fid();
            (8w0, 8w1) : do_ne_update_curr_fid();
            (8w0, 8w0) : do_ne_read_curr_fid();
        }
        const default_action = NoAction;
        size = 4;
    }

    // ── Stage 6: running top-2 bid ───────────────────────────────────────────
    // PHV input: top2_cand (bit<16>, set at stage 4).
    Register<bit<16>, bit<9>>(512) reg_curr_sec;

    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_sec) ra_ne_curr_sec = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            if (s < ig_md.top2_cand) { s = ig_md.top2_cand; }
        }
    };
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_curr_sec) ra_epoch_curr_sec = {
        void apply(inout bit<16> s, out bit<16> old_val) {
            old_val = s;
            s = ig_md.top2_cand;
        }
    };

    action do_ne_curr_sec() {
        ig_md.old_curr_sec = ra_ne_curr_sec.execute(ig_tm_md.ucast_egress_port);
    }
    action do_epoch_curr_sec() {
        ig_md.old_curr_sec = ra_epoch_curr_sec.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(6)
    table tbl_curr_sec {
        key     = { ig_md.epoch_expired : exact; }
        actions = { do_ne_curr_sec; do_epoch_curr_sec; NoAction; }
        const entries = {
            8w0 : do_ne_curr_sec();
            8w1 : do_epoch_curr_sec();
        }
        const default_action = NoAction;
        size = 2;
    }

    // ── Stage 7: committed top-1 bid ─────────────────────────────────────────
    // PHV input (epoch case): old_curr_bid (bit<16>).
    // Non-epoch packets (epoch_expired=0) → do_ne_max_bid (read only).
    Register<bit<16>, bit<9>>(512) reg_max_bid;

    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_max_bid) ra_ne_max_bid = {
        void apply(inout bit<16> s, out bit<16> val) { val = s; }
    };
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_max_bid) ra_epoch_max_bid = {
        void apply(inout bit<16> s, out bit<16> val) {
            s   = ig_md.old_curr_bid;
            val = ig_md.old_curr_bid;
        }
    };

    action do_ne_max_bid() {
        ig_md.reg_max_bid_val = ra_ne_max_bid.execute(ig_tm_md.ucast_egress_port);
    }
    action do_epoch_max_bid() {
        ig_md.reg_max_bid_val = ra_epoch_max_bid.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(7)
    table tbl_max_bid {
        key     = { ig_md.epoch_expired : exact; }
        actions = { do_ne_max_bid; do_epoch_max_bid; NoAction; }
        const entries = {
            8w0 : do_ne_max_bid();
            8w1 : do_epoch_max_bid();
        }
        const default_action = NoAction;
        size = 2;
    }

    // ── Stage 8: committed top-1 fid ─────────────────────────────────────────
    // PHV input (epoch case): old_curr_fid (bit<16>).
    Register<bit<16>, bit<9>>(512) reg_max_fid;

    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_max_fid) ra_ne_max_fid = {
        void apply(inout bit<16> s, out bit<16> val) { val = s; }
    };
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_max_fid) ra_epoch_max_fid = {
        void apply(inout bit<16> s, out bit<16> val) {
            s   = ig_md.old_curr_fid;
            val = ig_md.old_curr_fid;
        }
    };

    action do_ne_max_fid() {
        ig_md.reg_max_fid_val = ra_ne_max_fid.execute(ig_tm_md.ucast_egress_port);
    }
    action do_epoch_max_fid() {
        ig_md.reg_max_fid_val = ra_epoch_max_fid.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(8)
    table tbl_max_fid {
        key     = { ig_md.epoch_expired : exact; }
        actions = { do_ne_max_fid; do_epoch_max_fid; NoAction; }
        const entries = {
            8w0 : do_ne_max_fid();
            8w1 : do_epoch_max_fid();
        }
        const default_action = NoAction;
        size = 2;
    }

    // ── Stage 9: committed top-2 bid + PHV fid_sub ───────────────────────────
    // Two tables in the same stage with no dependency between them:
    //   tbl_sec:     SALU on reg_sec (reads old_curr_sec from stage 6)
    //   tbl_fid_sub: PHV subtraction (reads pkt_fid16 and reg_max_fid_val
    //                from stage 8 — both available, not written by tbl_sec)
    Register<bit<16>, bit<9>>(512) reg_sec;

    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_sec) ra_ne_sec = {
        void apply(inout bit<16> s, out bit<16> val) { val = s; }
    };
    RegisterAction<bit<16>, bit<9>, bit<16>>(reg_sec) ra_epoch_sec = {
        void apply(inout bit<16> s, out bit<16> val) {
            s   = ig_md.old_curr_sec;
            val = ig_md.old_curr_sec;
        }
    };

    action do_ne_sec() {
        ig_md.reg_sec_val = ra_ne_sec.execute(ig_tm_md.ucast_egress_port);
    }
    action do_epoch_sec() {
        ig_md.reg_sec_val = ra_epoch_sec.execute(ig_tm_md.ucast_egress_port);
    }
    @stage(9)
    table tbl_sec {
        key     = { ig_md.epoch_expired : exact; }
        actions = { do_ne_sec; do_epoch_sec; NoAction; }
        const entries = {
            8w0 : do_ne_sec();
            8w1 : do_epoch_sec();
        }
        const default_action = NoAction;
        size = 2;
    }

    // fid_sub = pkt_fid16 − reg_max_fid_val.  Zero iff this flow is the winner.
    // Both operands are plain bit<16> PHV fields — no slice needed.
    action compute_fid_sub() {
        ig_md.fid_sub = ig_md.pkt_fid16 - ig_md.reg_max_fid_val;
    }
    @stage(9)
    table tbl_fid_sub {
        actions              = { compute_fid_sub; }
        const default_action = compute_fid_sub;
        size = 1;
    }

    // ── Stage 10: classify + write results ──────────────────────────────────
    // tbl_classify was eliminated.  tbl_set_flags keys directly on fid_sub:
    //   fid_sub == 0   → mark_winner  (pkt_fid16 == reg_max_fid → this flow won)
    //   fid_sub != 0   → mark_loser   (default)
    //
    // WIN=0 packets skip tbl_fid_sub so fid_sub stays at the parser-init value
    // of 0xFFFF, which is non-zero → always hits mark_loser. ✓
    //
    // tbl_set_flags is a DYNAMIC table (no const entries) so that BFRT can
    // locate the key field in context.json.  Tables with const entries on small
    // metadata keys may be compiled to gateway conditionals; when that happens
    // the BFRT runtime cannot find the key field and emits:
    //   "ERROR ig_md.* Context json node not found for the key field"
    // The control plane must install one static entry: fid_sub=0 → mark_winner.

    action mark_probe_winner() {
        hdr.tcp_bid_w3.win     = 1w1;
        hdr.tcp_bid_w1.datareq = ig_md.reg_sec_val;
        ig_tm_md.qid = 4;
    }
    
    action mark_probe_loser() {
        hdr.tcp_bid_w3.win     = 1w0;
        hdr.tcp_bid_w1.datareq = ig_md.reg_max_bid_val;
        ig_tm_md.qid = 0;
    }

    action mark_data_winner() {
        ig_tm_md.qid = 4;
    }

    action mark_data_loser() {
        ig_tm_md.qid = 0;
    }

    @stage(10)
    table tbl_set_flags_probe {
        key     = { ig_md.fid_sub : exact; }
        actions = { mark_probe_winner; mark_probe_loser; }
        // Control plane installs: fid_sub=0 → mark_probe_winner().
        // All other fid_sub values (losers and WIN=0) hit default.
        default_action = mark_probe_loser();
        size = 1024;
    }

    @stage(10)
    table tbl_set_flags_data {
        key     = { ig_md.fid_sub : exact; }
        actions = { mark_data_winner; mark_data_loser; }
        // Control plane installs: fid_sub=0 → mark_data_winner().
        // All other fid_sub values (losers and WIN=0) hit default.
        default_action = mark_data_loser();
        size = 1024;
    }


    @stage(0)
    action set_ipv4_hlen_20() { ig_md.ipv4_hlen_bytes = 16w20; }
    @stage(0)
    action set_ipv4_hlen_24() { ig_md.ipv4_hlen_bytes = 16w24; }
    @stage(0)
    action set_ipv4_hlen_28() { ig_md.ipv4_hlen_bytes = 16w28; }
    @stage(0)
    action set_ipv4_hlen_32() { ig_md.ipv4_hlen_bytes = 16w32; }
    @stage(0)
    action set_ipv4_hlen_36() { ig_md.ipv4_hlen_bytes = 16w36; }
    @stage(0)
    action set_ipv4_hlen_40() { ig_md.ipv4_hlen_bytes = 16w40; }
    @stage(0)
    action set_ipv4_hlen_44() { ig_md.ipv4_hlen_bytes = 16w44; }
    @stage(0)
    action set_ipv4_hlen_48() { ig_md.ipv4_hlen_bytes = 16w48; }
    @stage(0)
    action set_ipv4_hlen_52() { ig_md.ipv4_hlen_bytes = 16w52; }
    @stage(0)
    action set_ipv4_hlen_56() { ig_md.ipv4_hlen_bytes = 16w56; }
    @stage(0)
    action set_ipv4_hlen_60() { ig_md.ipv4_hlen_bytes = 16w60; }
    
    @stage(0)
    table tbl_ipv4_hlen_bytes {
        key = {
            hdr.ipv4.ihl : exact;
        }
        actions = {
            set_ipv4_hlen_20;
            set_ipv4_hlen_24;
            set_ipv4_hlen_28;
            set_ipv4_hlen_32;
            set_ipv4_hlen_36;
            set_ipv4_hlen_40;
            set_ipv4_hlen_44;
            set_ipv4_hlen_48;
            set_ipv4_hlen_52;
            set_ipv4_hlen_56;
            set_ipv4_hlen_60;
            NoAction;
        }
        const entries = {
            4w5  : set_ipv4_hlen_20();
            4w6  : set_ipv4_hlen_24();
            4w7  : set_ipv4_hlen_28();
            4w8  : set_ipv4_hlen_32();
            4w9  : set_ipv4_hlen_36();
            4w10 : set_ipv4_hlen_40();
            4w11 : set_ipv4_hlen_44();
            4w12 : set_ipv4_hlen_48();
            4w13 : set_ipv4_hlen_52();
            4w14 : set_ipv4_hlen_56();
            4w15 : set_ipv4_hlen_60();
        }
        const default_action = NoAction;
        size = 11;
    }


    action compute_tcp_len16() {
        ig_md.tcp_len16 = hdr.ipv4.total_len - ig_md.ipv4_hlen_bytes;
    }
    
    @stage(1)
    table tbl_tcp_len16 {
        actions = { compute_tcp_len16; }
        const default_action = compute_tcp_len16;
        size = 1;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Apply block
    // ─────────────────────────────────────────────────────────────────────────
    apply {
        forward.apply();       // stage 0: always

        if (hdr.ipv4.isValid() && hdr.tcp.isValid()) {
            tbl_ipv4_hlen_bytes.apply();
            tbl_tcp_len16.apply();

            // Count every IPv4/TCP packet the switch sees.
            tcp_all_cnt.count(1w0);
            // Count packets where the BID option was parsed successfully.
            if (ig_md.do_market == 1) {
                bid_parsed_cnt.count(1w0);
            }

            // Auction / epoch logic runs ONLY for BID packets (do_market=1:
            // probes carrying a real bid; ACK echoes excluded by the parser).
            //
            // Data packets and ACKs must NOT touch the auction registers.
            // An epoch flip triggered by a bid-less packet resets
            // reg_curr_bid/fid to 0; if no probe then lands within that
            // epoch, the next flip commits reg_max_fid = 0 — an "empty
            // auction" in which EVERY flow loses.  Data packets tick at
            // line rate (>> epoch rate) while probes tick at ~1/RTT, so
            // under congestion most epochs would be empty and all senders
            // collapse to cwnd=1 (observed as the two-sender lock-up).
            //
            // Probe-driven epochs cannot stall: every active flow keeps a
            // probe running, so the clock advances whenever there is
            // anything to auction.
            //
            // Second-pass gate: packets re-entering from the loopback cable
            // (ingress 172/140) already went through the auction at the
            // shared bottleneck on their first pass.  Running it again at
            // the receiver-port index would make every probe a single-bidder
            // winner and overwrite the first-pass verdict/payment.
            if (ig_md.do_market == 1 &&
                ig_intr_md.ingress_port != LOOPBACK_PORT_A &&
                ig_intr_md.ingress_port != LOOPBACK_PORT_B) {
                tbl_epoch.apply();       // stage 1
                tbl_curr_bid.apply();    // stage 2
                tbl_diff_top2.apply();   // stage 3
                tbl_stage4_phv.apply();  // stage 4
                tbl_curr_fid.apply();    // stage 5
                tbl_curr_sec.apply();    // stage 6
                tbl_max_bid.apply();     // stage 7
                tbl_max_fid.apply();     // stage 8
                tbl_sec.apply();         // stage 9

                if (ig_md.pkt_auc_win == 1) {
                    tbl_fid_sub.apply(); // stage 9
                }
                if (ig_md.pkt_is_probe == 1) {
                    tbl_set_flags_probe.apply();
                } else {
                    tbl_set_flags_data.apply();
                }
            }
        }
    }
}

// ============================================================
// Egress — minimal pass-through
// ============================================================
// Egress parser extracts only ethernet + ipv4.  TCP + BID option bytes were
// emitted by the ingress deparser and are forwarded as unextracted remainder.

parser MyEgressParser(
        packet_in pkt,
        out header_t hdr,
        out egress_metadata_t eg_md,
        out egress_intrinsic_metadata_t eg_intr_md) {
    state start {
        pkt.extract(eg_intr_md);
        pkt.extract(hdr.ethernet);
        pkt.extract(hdr.ipv4);
        transition accept;
    }
}

control MyEgress(
        inout header_t hdr,
        inout egress_metadata_t eg_md,
        in egress_intrinsic_metadata_t eg_intr_md,
        in egress_intrinsic_metadata_from_parser_t eg_intr_md_from_prsr,
        inout egress_intrinsic_metadata_for_deparser_t ig_intr_dprs_md,
        inout egress_intrinsic_metadata_for_output_port_t eg_intr_oport_md) {
    apply { }
}

control MyEgressDeparser(
        packet_out pkt,
        inout header_t hdr,
        in egress_metadata_t eg_md,
        in egress_intrinsic_metadata_for_deparser_t ig_intr_dprs_md) {
    apply {
        pkt.emit(hdr.ethernet);
        pkt.emit(hdr.ipv4);
    }
}

// ============================================================
// Top-level instantiation
// ============================================================

Pipeline(
    SwitchIngressParser(),
    SwitchIngress(),
    SwitchIngressDeparser(),
    MyEgressParser(),
    MyEgress(),
    MyEgressDeparser()) pipe;

Switch(pipe) main;


