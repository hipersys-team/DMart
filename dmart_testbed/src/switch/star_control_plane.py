#!/usr/bin/env python3
# Appendix E.1 (Fig 22): all eight hosts reach each other directly.
# Hosts come from hosts.py (or your hosts_local.py). Options: --dry-run, --counters, --list-tables.
import control_plane
control_plane.main('star')
