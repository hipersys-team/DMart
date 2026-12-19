# The testbed hosts as the experiment scripts see them.
#
# The names are labels (host1 .. host8); only the addresses need to be yours.
# A sender learns which label it is from DMART_HOST (e.g. `sudo DMART_HOST=host1
# ./sweep.sh ...`) or, if unset, from its own host name. Edit this file, or put
# the same variables in testbed_hosts_local.py next to it (ignored by git).
SENDERS = ['host1', 'host2']                # the two senders of Figs 16 and 17
RECEIVER_OF = {'host1': '192.168.1.3',      # each sender's receiver: the receiver's data-plane IP
               'host2': '192.168.1.4'}
LINK_GBPS = 50                              # bottleneck link rate used for load and ideal-FCT math
STAR_HOSTS = {                              # Fig 22: all eight hosts, name -> data-plane IP
    'host1': '192.168.1.1', 'host2': '192.168.1.2', 'host3': '192.168.1.3', 'host4': '192.168.1.4',
    'host5': '192.168.1.5', 'host6': '192.168.1.6', 'host7': '192.168.1.7', 'host8': '192.168.1.8',
}
SSH_DOMAIN = ''                             # appended to a label for ssh/scp when SSH_HOST has no entry
SSH_HOST = {}                               # label -> ssh address of that machine, e.g. {'host1': 'sender-a.example.edu'}
try:
    from testbed_hosts_local import *   # noqa: F401,F403
except ImportError:
    pass
