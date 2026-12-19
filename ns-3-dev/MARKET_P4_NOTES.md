# `pfc_setup2.p4` – Market queue (MAX_OVERSUB = 4)

## BID option (matches eBPF `bid_sockops.bpf.c`)

| Byte(s) | Field        | Notes |
|---------|--------------|--------|
| 0       | kind         | 9 |
| 1       | len          | **11** |
| 2–5     | bid          | BE |
| 6–7     | datareq      | switch writes payment / link price |
| 8–9     | flowid       | BE |
| 10      | auctionflag  | WIN, USH, … — **no appid** |

## Dataplane behaviour

- **`reg_curr_*`**: each **data** segment (**TCP payload length > 0**) merges `(bid, flowid)` into the top-5 sorted structure (same logic as the old probe path).
- **`reg_max_*`**: on **epoch** expiry, sorted `curr` is copied to `reg_max`, oversub/grey updated, `curr` cleared.
- **Per data packet**: (1) classify vs **current** `reg_max` and rewrite WIN/LOSE / `datareq`; (2) **then** merge this packet’s bid into `curr` for the **next** epoch.
- **Pure ACKs** (IPv4 TCP payload length 0): no epoch / `reg_max` / `curr` side effects; BID option not modified; **qid** 7.

## Host stack

- **`flow_gen` / `bid_updater`**: `bid_tx_val` is `{ bid, flowid, enabled }` only (no `appid`).
- Rebuild eBPF after changing `bid_common.h`: `make -f Makefile.ebpf clean && make -f Makefile.ebpf`.
