# Site table for the control-plane scripts (dumbbell_control_plane.py, star_control_plane.py).
#
# One line per host: name -> (MAC of the NIC cabled to the switch, Tofino dev port, IP).
# The names and values here are PLACEHOLDERS. Put your own in a file hosts_local.py
# next to this one, with the same variables; it is ignored by git and overrides this file.
HOSTS = {
    'host1': ('02:00:00:00:00:01', 52, '192.168.1.1'),
    'host2': ('02:00:00:00:00:02', 48, '192.168.1.2'),
    'host3': ('02:00:00:00:00:03', 44, '192.168.1.3'),
    'host4': ('02:00:00:00:00:04', 40, '192.168.1.4'),
    'host5': ('02:00:00:00:00:05', 36, '192.168.1.5'),
    'host6': ('02:00:00:00:00:06', 32, '192.168.1.6'),
    'host7': ('02:00:00:00:00:07', 28, '192.168.1.7'),
    'host8': ('02:00:00:00:00:08', 24, '192.168.1.8'),
}

# Dumbbell bottleneck: a loopback cable between two switch ports. Side A sends
# into LOOP_A; the packets come back in on LOOP_B and are forwarded to side B.
# Side B sends into LOOP_B; they come back on LOOP_A and go to side A.
LOOP_A = 172
LOOP_B = 140

# Which hosts take part. Paper Section 7 (Figs 16, 17): two sender-receiver pairs
# over the bottleneck. Appendix E.1 (Fig 22): all eight hosts in a star.
DUMBBELL_A = ['host1', 'host2']     # senders
DUMBBELL_B = ['host3', 'host4']     # receivers
STAR = ['host1', 'host2', 'host3', 'host4', 'host5', 'host6', 'host7', 'host8']

try:
    from hosts_local import *   # noqa: F401,F403  (your real values, if the file exists)
except ImportError:
    pass
