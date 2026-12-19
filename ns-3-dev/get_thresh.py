import math
import numpy as np
import matplotlib.pyplot as plt
import sys
import glob
import os
import csv
from scipy.stats import gaussian_kde

num_levels = 8
thresh = []
fs = []
debug = 0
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

# glob.glob() return a list of file name with specified pathname
# usage: get_thresh.py [flowsize_trace.txt] [priority_thresholds.txt]
filepath = sys.argv[1] if len(sys.argv) > 1 else 'results/AITraces/flowsize_trace.txt'
out_path = sys.argv[2] if len(sys.argv) > 2 else 'priority_thresholds.txt'
filed = open(filepath, "r+")
value = filed.readlines()
index = 0

for line in value:
  fsval = float(line.split(' ')[0])
  fs.append(fsval) 

kde = gaussian_kde(fs)
x_values = np.linspace(0, max(fs), 5000)
pdf_values = kde.evaluate(x_values)
cdf_values = custom_cumtrapz(pdf_values, x_values) # initial=0 sets the first value to 0
cdf_values = cdf_values/max(cdf_values)





levels = np.arange(0, num_levels)
print(levels)
thresh_values = levels/num_levels
print(thresh_values)

for k in range(num_levels):
  print(thresh_values[k])
  ind = np.where(cdf_values < thresh_values[k])[0]
  print(ind)
  v = 0
  if (ind.size > 0):
    v = np.asarray(ind)[-1]
  print(v)
  thresh.append(int(np.round(x_values[v])))
  #print(thresh[-1])

#thresh = np.round(thresh)
print(thresh)
sample = [1 for k in range(num_levels)]
data_to_save = np.vstack((levels, thresh)).T # .T is for transpose
np.savetxt("priority_thresholds.txt", data_to_save, delimiter=',', comments='', fmt = '%.0f')

if (debug == 1):
  plt.figure()
  plt.plot(x_values, cdf_values, color='red', linewidth=3, label='Kernel Density Estimation (KDE) - Smooth')
  plt.plot(thresh, sample, linestyle=' ', marker='o')
  plt.title("Flowsize CDF distribution")
  plt.legend()
  plt.show()
