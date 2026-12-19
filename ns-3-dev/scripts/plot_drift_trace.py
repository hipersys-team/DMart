"""Plot workload_drift_trace.csv mix vs epoch.

Usage (from ns-3-dev):
  python3 scripts/plot_drift_trace.py [trace.csv]
"""

import sys

import matplotlib.pyplot as plt

trace = sys.argv[1] if len(sys.argv) > 1 else "workload_drift_trace.csv"

epochs, load, sh, sl, dl, cl, fl, bl, burst, hp = (
    [] for _ in range(10)
)

with open(trace) as f:
    for line in f:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        p = line.split(",")
        seed, ld, short, dlp, clp, flp, slp, is_burst, is_hp = p[:9]
        sl_v, dl_v, cl_v, fl_v = map(float, (slp, dlp, clp, flp))
        epochs.append(int(seed))
        load.append(float(ld))
        sh.append(float(short))
        sl.append(sl_v)
        dl.append(dl_v)
        cl.append(cl_v)
        fl.append(fl_v)
        bl.append(1.0 - sl_v - dl_v - cl_v - fl_v)
        burst.append(int(is_burst))
        hp.append(int(is_hp))

fig, axes = plt.subplots(3, 1, figsize=(11, 8.5), sharex=True)

ax = axes[0]
ax.plot(epochs, load, label="load", color="C0")
ax.plot(epochs, sh, label="short percent (sh)", color="0.45", linestyle="--")
ax.set_ylabel("Fraction")
ax.set_ylim(0, 1.05)
ax.set_title("Offered load and short-flow share")
ax.legend(loc="best", frameon=False)
ax.grid(True, alpha=0.3)

ax = axes[1]
ax.plot(epochs, sl, label="SRPT sl")
ax.plot(epochs, dl, label="deadline dl")
ax.plot(epochs, cl, label="coflow cl")
ax.plot(epochs, fl, label="min-bw fl")
ax.plot(epochs, bl, label="best-effort bl")
ax.set_ylabel("Mix fraction")
ax.set_ylim(0, 0.85)
ax.set_title("Traffic mix by class")
ax.legend(loc="best", ncol=3, frameon=False)
ax.grid(True, alpha=0.3)

ax = axes[2]
ax.step(epochs, burst, where="mid", label="burst", color="C1")
ax.step(epochs, hp, where="mid", label="hotspot", color="C3")
ax.set_xlabel("Epoch")
ax.set_ylabel("Flag")
ax.set_ylim(-0.05, 1.15)
ax.set_title("Burst and hotspot")
ax.legend(loc="best", frameon=False)
ax.grid(True, alpha=0.3)

fig.tight_layout()
plt.show()
