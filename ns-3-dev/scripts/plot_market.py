import math
import numpy as np
import matplotlib.pyplot as plt
import sys
import glob
import os
import csv
from scipy.stats import gaussian_kde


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

strr = ['Max Bid' , 'Link Price', 'Current Max Bid', 'Current Link Price', 'Max Flow', 'Current Max Flow', 'Current Second Max Flow']
lst = [2,3]
no = 0

for file in glob.glob('results_dumbbell/queueTraces/auctionstatus*.txt', recursive=True):
  filed = open(file, "r+")
  value = filed.readlines()
  maxbid_data = []
  secmaxbid_data = []
  maxfid_data = []
  rmaxbid_data = []
  rsecmaxbid_data = []
  rmaxfid_data = []
  rsecmaxfid_data = []
  time_data = []
  for line in value:
     time = float(line.split(' ')[0])
     mb = float(line.split(' ')[2])
     secmb = float(line.split(' ')[4])
     rmb = float(line.split(' ')[6])
     rsecmb = float(line.split(' ')[8])
     mf = float(line.split(' ')[10])
     rmf = float(line.split(' ')[12])
     rsecmf = float(line.split(' ')[14])
     
     if ((mb < 2000) and (secmb < 2000) and (rmb < 2000) and (rsecmb < 2000)): 
       maxbid_data.append(mb)
       maxfid_data.append(mf)
       secmaxbid_data.append(secmb)
       rmaxbid_data.append(rmb)
       rmaxfid_data.append(rmf)
       rsecmaxbid_data.append(rsecmb)
       rsecmaxfid_data.append(rsecmf)
       time_data.append(time)
  markettraces = [time_data, maxbid_data, secmaxbid_data, rmaxbid_data, rsecmaxbid_data, maxfid_data, rmaxfid_data, rsecmaxfid_data]

  kde = gaussian_kde(maxbid_data)
  x_values = np.linspace(min(maxbid_data), max(secmaxbid_data), 1000)
  pdf_values = kde.evaluate(x_values)
  cdf_values = custom_cumtrapz(pdf_values, x_values) # initial=0 sets the first value to 0

  data_to_save = np.vstack((np.round(x_values), np.round(cdf_values, 2))).T # .T is for transpose

  # Use np.savetxt to save the data.
  # `delimiter=','` specifies the comma separator.
  # `fmt='%f'` formats the numbers as floats.
  np.savetxt("secbid_cdf_{}.txt".format(no), data_to_save, delimiter=',', comments='', fmt = '%.2f')
  

  plt.figure()
  plt.plot(x_values, pdf_values, color='red', linewidth=3, label='Kernel Density Estimation (KDE) - Smooth')
  plt.title("MAx Bid distribution")
  plt.legend()
  plt.show()

  plt.figure()
  plt.plot(x_values, cdf_values, color='red', linewidth=3, label='Kernel Density Estimation (KDE) - Smooth')
  plt.xlabel("Maxbid", fontsize=13)
  plt.ylabel("CDF", fontsize=13)
  plt.xticks(fontsize=12)
  plt.yticks(fontsize=12)
  plt.title("MAx Bid CDF distribution")
  plt.legend()
  plt.show()
  
  
  plt.figure()
  for i in lst:
    plt.plot(markettraces[0], markettraces[i+1], label = strr[i])
  plt.title("Bids")
  plt.legend()
  plt.show()
  
  plt.figure()
  for i in range(2):
    plt.plot(markettraces[0], markettraces[i+1], label = strr[i])
  plt.title("Bids")
  plt.legend()
  plt.show()

  plt.figure()
  for i in range(3):
    plt.plot(markettraces[0], markettraces[i+5], label = strr[i+4])
  plt.title("Flows")
  plt.legend()
  plt.show()
  
  no = no + 1
