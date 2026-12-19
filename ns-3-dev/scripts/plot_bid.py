import math
import numpy as np
import os as _os
import matplotlib
# headless by default: the figures below are debugging aids (debug=1); set MPLBACKEND to
# an interactive backend to look at them
matplotlib.use(_os.environ.get('MPLBACKEND', 'Agg'))
import matplotlib.pyplot as plt
import sys
import glob
import os
import csv
from scipy.stats import gaussian_kde
from scipy.interpolate import PchipInterpolator


# --- Define a custom cumtrapz function as a fallback ---
def custom_cumtrapz(y, x):
    """
    Performs cumulative trapezoidal integration using NumPy.
    This is a fallback for scipy.integrate.cumtrapz if it's not available.
    """
    if len(x) != len(y) or len(x) < 2:
        raise ValueError("Input arrays must have the same length and at least two points.")
    
    # Calculate the width of each segment (dx)
    dx = np.diff(x)
    # Calculate the average height of the trapezoid for each segment
    avg_height = (y[:-1] + y[1:]) / 2
    # Calculate the area of each trapezoid (height * width)
    segment_areas = avg_height * dx
    # Compute the cumulative sum of the areas
    cumulative_sum = np.cumsum(segment_areas)
    # The CDF starts at 0, so we prepend a 0 to the result
    return np.insert(cumulative_sum, 0, 0.0)


mtu = 1500
nnodes = 0
markettraces = []
gamma = 0.5
max_bid = 1500

no = 0
debug = 0 

import argparse
_ap = argparse.ArgumentParser(description='Update the global price CDF (ewma_bid_cdf.txt) from the maxbid traces of a run.')
_ap.add_argument('idd', type=int, nargs='?', default=0, help='run id (informational)')
_ap.add_argument('ff', type=int, nargs='?', default=1, help='1 = use simulator samples; 0 = linear-ramp bootstrap')
_ap.add_argument('--results', default='results', help='trace directory of the run (default results/)')
_ap.add_argument('--gamma', type=float, default=gamma, help='EWMA weight of the new sample CDF (default %.2f)' % gamma)
_ap.add_argument('--out', default='ewma_bid_cdf.txt', help='EWMA price CDF file to read/update')
_args = _ap.parse_args()
idd = _args.idd
ff = _args.ff
gamma = _args.gamma
results_dir = _args.results
ewma_path = _args.out

maxbid_data = []
prev_cdf = []
prev_bid = []
smooth_cdf = []
cdf_values = []
x_values = []
no_samples = False

if (ff==1):
  for file in glob.glob(os.path.join(results_dir, 'AITraces', 'maxbid-*.dat')):
    filed = open(file, "r+")
    value = filed.readlines()
    for line in value:
       mb = float(line.split(' ')[-1])
       maxbid_data.append(mb)
    no = no + 1
  
  if len(maxbid_data) == 0:
    # No new samples this run. If history exists we must keep it untouched
    # (gamma=0); only a truly fresh start (no history either) may bootstrap
    # with the linear ramp at full weight (handled below).
    no_samples = True
    x_values = np.arange(0, max_bid+1, 1)
    cdf_values = x_values/max(x_values)
  else:
    values, counts = np.unique(maxbid_data, return_counts=True)
    # N+1 denominator: the empirical CDF must never reach exactly 1.0, or the
    # DP believes the top bid is a guaranteed win and flattens all urgency.
    cdfi = np.cumsum(counts) / (len(maxbid_data) + 1.0)
    x_values = np.arange(0, max_bid+1, 1)
    cdfi_x = np.interp(x_values, values, cdfi, left=0.0, right=cdfi[-1])

    kde = gaussian_kde(maxbid_data)
    pdf_values = kde.evaluate(x_values)
    if (debug==1):
      plt.figure()
      plt.plot(x_values, pdf_values, color='red', linewidth=3, label='KDE PDF')
      plt.title("Max Bid PDF distribution")
      plt.xlabel('Bid')
      plt.ylabel('Density')
      plt.legend()
      plt.show()

    #cdf_values = custom_cumtrapz(pdf_values, x_values) # initial=0 sets the first value to 0
    #cdf_values = cdf_values/max(cdf_values)
    cdf_values = cdfi_x

else:
  gamma = 1
  x_values = np.arange(0, max_bid+1, 1)
  cdf_values = x_values/max(x_values)

lines = []
if os.path.exists(ewma_path):
  filedd = open(ewma_path, 'r+')
  lines = filedd.readlines()
if (len(lines) > 0):
  for line in lines:
    prev_bid.append(float(line.split(',')[0]))
    prev_cdf.append(float(line.split(',')[1]))
  
  maxx = int(max(prev_bid))
  prev_bid = prev_bid + [i for i in range(maxx+1, max_bid+1)]
  # extend with the last observed value, not a hard 1.0
  prev_cdf = prev_cdf + [prev_cdf[-1] for i in range(maxx+1, max_bid+1)]

  if no_samples:
    # No new samples this run: carry the existing EWMA history through
    # unchanged instead of blending in the placeholder linear ramp.
    print("plot_bid: no maxbid samples found; keeping existing ewma_bid_cdf.txt")
    gamma = 0

else:
  if no_samples:
    print("plot_bid: no maxbid samples and no history; bootstrapping with linear CDF")
    gamma = 1
  # Fresh start (no or empty history): zero history, and give the new data
  # full weight -- EWMA-ing fresh data against zeros would halve the CDF and
  # make every bid look like a coin flip at best.
  prev_bid = x_values
  prev_cdf = np.zeros(np.shape(x_values))
  gamma = 1


for k in range(len(cdf_values)):
  smooth_cdf.append(prev_cdf[k]*(1-gamma) + cdf_values[k]*gamma)

smooth_cdf = np.array(smooth_cdf)
# 6-decimal precision: rounding to 2 decimals turned every probability >=
# 0.995 into a hard 1.00, which the DP read as "this bid cannot lose".
data_to_save = np.vstack((np.round(x_values), np.round(cdf_values, 6))).T # .T is for transpose
smooth_data = np.vstack((np.round(x_values), np.round(smooth_cdf, 6))).T # .T is for transpose

# Use np.savetxt to save the data.
# `delimiter=','` specifies the comma separator.
# `fmt='%f'` formats the numbers as floats.
np.savetxt("bid_cdf_{}.txt".format(no), data_to_save, delimiter=',', comments='', fmt = '%.6f')
np.savetxt(ewma_path, smooth_data, delimiter=',', comments='', fmt = '%.6f')
#np.savetxt("ewma_bid_cdf_{}.txt".format(idd), smooth_data, delimiter=',', comments='', fmt = '%.2f')

if (debug == 1):
  fig, axs = plt.subplots(1, 2, tight_layout=True)
  axs[0].plot(x_values, cdf_values, linewidth=3, label='This run')
  axs[0].set_title('Raw Bid CDF')
  axs[0].set_xlabel('Bid', fontsize=13)
  axs[0].set_ylabel('CDF', fontsize=13)
  axs[0].legend()

  axs[1].plot(x_values, smooth_cdf, linewidth=3, label='EWMA')
  axs[1].set_title('EWMA CDF')
  axs[1].set_xlabel('Bid', fontsize=13)
  axs[1].set_ylabel('CDF', fontsize=13)
  axs[1].legend()

  plt.show()

