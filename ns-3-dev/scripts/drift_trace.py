import math
import random
import csv
import sys

# Columns (no header): seed,load,sh,dl,cl,fl,sl,burst,hotspot
# Best-effort is the remainder: 1 - sl - dl - cl - fl
# fl is min-bw / fairness traffic: small (~10%) but drifts across epochs.
#
# Usage (from ns-3-dev):  python3 scripts/drift_trace.py [outfile]

num_runs = 43
out_path = sys.argv[1] if len(sys.argv) > 1 else "workload_drift_trace.csv"

pi = 3.14
min_load = 0.4
max_load = 0.9
burst_prob = 0.15
hp_prob = 0.1

p_stay = 0.5
sh = 0.7
fl = 0.10


def clip(x, lo, hi):
    return max(lo, min(hi, x))


with open(out_path, "w", newline="") as f:
    writer = csv.writer(f)
    for k in range(num_runs):
        seed = k + 1
        noise = random.uniform(-0.05, 0.05)
        load = min_load + (max_load - min_load) * math.sin(k * pi / num_runs) + noise

        dt = math.sin(k * pi / num_runs)
        noise1 = random.uniform(-0.15, 0.15)
        sl = 0.4 + 0.2 * dt + noise1
        bl = random.uniform(0.05, 0.15)
        noise2 = random.uniform(-0.009, 0.009)
        cl = 0.05 * (1 - dt) + 0.011 + noise2

        # ~10% min-bw: sine over epochs, plus a sticky walk, clamped small.
        fl_center = 0.10 + 0.04 * math.sin(2 * k * pi / num_runs)
        if random.random() > p_stay:
            fl = clip(fl + random.uniform(-0.04, 0.04), 0.05, 0.16)
        fl = clip(0.6 * fl + 0.4 * fl_center + random.uniform(-0.015, 0.015), 0.05, 0.16)

        # Leave at least 10% for deadline after sl/cl/bl/fl.
        parts = [sl, cl, bl, fl]
        total = sum(parts)
        if total >= 0.90:
            scale = 0.90 / total
            sl, cl, bl, fl = [p * scale for p in parts]
        sl = clip(sl, 0.05, 0.90)
        cl = clip(cl, 0.0, 0.20)
        fl = clip(fl, 0.05, 0.16)
        bl = clip(bl, 0.0, 0.20)
        dl = 1.0 - sl - cl - bl - fl
        if dl < 0.10:
            # Steal from SRPT first so min-bw stays near 10%.
            steal = 0.10 - dl
            sl = max(0.05, sl - steal)
            dl = 1.0 - sl - cl - bl - fl
            if dl < 0.10:
                steal = 0.10 - dl
                bl = max(0.0, bl - steal)
                dl = 1.0 - sl - cl - bl - fl

        tr_mix = random.random()
        if tr_mix > p_stay:
            sh = max(0.4, min(0.9, sh + random.uniform(-0.2, 0.2)))

        is_burst = 1 if random.random() < burst_prob else 0
        is_hp = 0
        if random.random() < hp_prob:
            is_hp = 1
            is_burst = 1

        writer.writerow([
            seed,
            f"{load:.2f}",
            f"{sh:.2f}",
            f"{dl:.3f}",
            f"{cl:.3f}",
            f"{fl:.3f}",
            f"{sl:.3f}",
            is_burst,
            is_hp,
        ])

print("Wrote {} ({} epochs)".format(out_path, num_runs))
