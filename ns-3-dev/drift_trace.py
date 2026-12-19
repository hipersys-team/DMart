import numpy as np
import math
import matplotlib.pyplot as plt
import random
import csv
import sys

num_runs = 40

pi = 3.14
min_load = 0.4
max_load = 0.9
burst_prob = 0.15
hp_prob = 0.1

p_stay = 0.5
regime = 0
sh = 0.7

with open("workload_drift_trace.csv", "w", newline="") as f:
  for k in range(num_runs):
    seed = k+1
    noise = random.uniform(-0.05, 0.05)
    load = min_load + (max_load - min_load)*math.sin(k*pi/num_runs) + noise
  
    dt = math.sin(k*pi/num_runs)
    noise1 = random.uniform(-0.15, 0.15)
    sl = 0.4 + 0.2*dt + noise1
    noise2 = random.uniform(-0.009, 0.009)
    cl = 0.05*(1-dt) + 0.011 + noise2
    dl = 1 - sl - cl  
  
    tr_mix = np.random.uniform(0,1)
    if (tr_mix > p_stay):
      sh = max(0.4, min(0.9, sh + random.uniform(-0.2, 0.2)))

  
    burst = np.random.uniform(0,1)
    if (burst < burst_prob):
      is_burst = 1
    else:
      is_burst = 0
  
    hp = np.random.uniform(0,1)
    if (hp < hp_prob):
      is_hp = 1
      is_burst = 1
    else:
      is_hp = 0
  
  
    writer = csv.writer(f)
    writer.writerow([
        seed,
        f"{load:.2f}",
        f"{sh:.2f}",
        f"{dl:.3f}",
        f"{cl:.3f}",
        is_burst,
        is_hp,
    ])
  
