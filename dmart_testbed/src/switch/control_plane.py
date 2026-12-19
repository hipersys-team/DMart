# Control plane for dmart_data_plane.p4. Run on the switch after bf_switchd has
# loaded the program and the ports are up (ports/pfcsetupmart.py).
#
#   python3 dumbbell_control_plane.py             paper Section 7, Figs 16 and 17
#   python3 star_control_plane.py                 eight hosts all-to-all, appendix E.1, Fig 22
# Options for either:
#   --counters       print the auction packet counters every 3 s instead of programming
#   --dry-run        print the forwarding entries, no switch needed
#   --list-tables    list the tables of the loaded program
#   --program NAME   the loaded P4 program's name if it is not dmart_data_plane
# (control_plane.py itself takes --topology dumbbell|star and the same options.)
#
# It fills the forwarding table from the host table in hosts.py (or your
# hosts_local.py) and installs the two entries that mark auction winners.
# The auction itself is entirely in the P4 program.
#
# Dumbbell: hosts within a side reach each other directly. Side A sends to side B
# out of port LOOP_A; the cable brings those packets back in on LOOP_B, where
# they are forwarded to the side-B host. Side B to side A is the mirror image.
# Star: every host reaches every other host directly.
import argparse
import sys
import time

from hosts import HOSTS, LOOP_A, LOOP_B, DUMBBELL_A, DUMBBELL_B, STAR


def mac(h):  return HOSTS[h][0]
def port(h): return HOSTS[h][1]


def all_to_all(entries, hosts):
    for src in hosts:
        for dst in hosts:
            if src != dst:
                entries.append((port(src), mac(dst), port(dst)))


def through_link(entries, side, other_side, link):
    """Traffic from `side` to `other_side` leaves on `link`. Packets that arrive on
    `link` (sent by the other side into the far end of the cable) and carry the
    MAC of a host on `side` are delivered to that host."""
    for src in side:
        for dst in other_side:
            entries.append((port(src), mac(dst), link))
    for dst in side:
        entries.append((link, mac(dst), port(dst)))


def build(topology):
    entries = []
    if topology == 'dumbbell':
        all_to_all(entries, DUMBBELL_A)
        all_to_all(entries, DUMBBELL_B)
        through_link(entries, DUMBBELL_A, DUMBBELL_B, LOOP_A)
        through_link(entries, DUMBBELL_B, DUMBBELL_A, LOOP_B)
        title = 'dumbbell: %s | %s, bottleneck ports %d/%d' % (' '.join(DUMBBELL_A), ' '.join(DUMBBELL_B), LOOP_A, LOOP_B)
    else:
        all_to_all(entries, STAR)
        title = 'star: %s' % ' '.join(STAR)
    return entries, title


def print_entries(entries, title):
    print(title)
    print('  %-12s %-20s %s' % ('in port', 'dst mac', 'out port'))
    for inp, dmac, outp in entries:
        print('  %-12s %-20s %s' % (inp, dmac, outp))
    print('  %d entries' % len(entries))


def connect(program):
    import os, glob
    sys.path.append(glob.glob('{}/lib/python*/site-packages/tofino'.format(os.environ['SDE_INSTALL']))[0])
    import bfrt_grpc.client as gc
    interface = gc.ClientInterface('localhost:50052', client_id=0, device_id=0)
    interface.bind_pipeline_config(program)   # the P4 program name bf_switchd loaded (its .conf "program-name")
    return gc, interface.bfrt_info_get(), gc.Target(device_id=0, pipe_id=0xffff)


def install_forwarding(gc, bfrt_info, target, entries):
    t = bfrt_info.table_get('SwitchIngress.forward')
    t.info.key_field_annotation_add('hdr.ethernet.dst_addr', 'mac')
    added = replaced = 0
    for inp, dmac, outp in entries:
        key = [t.make_key([gc.KeyTuple('hdr.ethernet.dst_addr', dmac),
                           gc.KeyTuple('ig_intr_md.ingress_port', inp)])]
        data = [t.make_data([gc.DataTuple('port', outp)], 'SwitchIngress.hit')]
        try:
            t.entry_add(target, key, data); added += 1
        except Exception:                      # already present from an earlier run: overwrite it
            t.entry_mod(target, key, data); replaced += 1
    print('forward table: %d entries added, %d replaced' % (added, replaced))


def install_winner_flags(gc, bfrt_info, target):
    # tbl_set_flags_* key on ig_md.fid_sub = pkt_fid16 - reg_max_fid_val.
    # fid_sub == 0: this flow holds the committed winner fid, mark it a winner.
    # Anything else (losers, and WIN=0 where fid_sub starts at 0xFFFF) takes the
    # table default, mark_*_loser.
    for table, action in (('SwitchIngress.tbl_set_flags_probe', 'SwitchIngress.mark_probe_winner'),
                          ('SwitchIngress.tbl_set_flags_data',  'SwitchIngress.mark_data_winner')):
        t = bfrt_info.table_get(table)
        key = [t.make_key([gc.KeyTuple('ig_md.fid_sub', 0)])]; data = [t.make_data([], action)]
        try:
            t.entry_add(target, key, data)
        except Exception:                      # already installed
            t.entry_mod(target, key, data)
        print('%s: fid_sub=0 -> %s' % (table, action.split('.')[-1]))


def read_counter(gc, bfrt_info, target, name):
    try:
        t = bfrt_info.table_get(name)
        for v, k in t.entry_get(target, [t.make_key([gc.KeyTuple('$COUNTER_INDEX', 0)])], {'from_hw': True}):
            print('  %s: %s packets' % (name, v.to_dict().get('$COUNTER_SPEC_PKTS', 'N/A')))
    except Exception as e:
        print('  %s: ERROR %s' % (name, e))


def main(default_topology='dumbbell'):
    ap = argparse.ArgumentParser(description='DMart switch control plane (see the header of this file)')
    ap.add_argument('--topology', choices=['dumbbell', 'star'], default=default_topology)
    ap.add_argument('--dry-run', action='store_true', help='print the forwarding entries and exit')
    ap.add_argument('--counters', action='store_true', help='poll the auction counters instead of programming')
    ap.add_argument('--list-tables', action='store_true', help='list the tables of the loaded program')
    ap.add_argument('--program', default='dmart_data_plane', help='name the P4 program was compiled under (default dmart_data_plane)')
    a = ap.parse_args()
    entries, title = build(a.topology)
    if a.dry_run:
        print_entries(entries, title)
        return
    gc, bfrt_info, target = connect(a.program)
    if a.list_tables:
        for t in sorted(bfrt_info.table_dict.keys()):
            print('  ' + t)
        return
    if a.counters:
        print('auction counters from hardware every 3 s, Ctrl-C to stop')
        try:
            while True:
                read_counter(gc, bfrt_info, target, 'SwitchIngress.tcp_all_cnt')
                read_counter(gc, bfrt_info, target, 'SwitchIngress.bid_parsed_cnt')
                print('---')
                time.sleep(3)
        except KeyboardInterrupt:
            pass
        return
    print_entries(entries, title)
    install_forwarding(gc, bfrt_info, target, entries)
    install_winner_flags(gc, bfrt_info, target)
    print('done. Run again with --counters to watch the auction counters.')


if __name__ == '__main__':
    main()
