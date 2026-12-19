import numpy as np
import math
import matplotlib.pyplot as plt
import random
import csv
import sys

cflow_id = []
cflow_order= []

#file = '/content/bid_cdf_0.txt'
file = sys.argv[1]
filed = open(file, "r+")
lines = filed.readlines()
idd = 0
order = 0
for line in lines:
  idd = int(line.split(' ')[0])
  order = int(line.split(' ')[2])
  cflow_id.append(idd)
  cflow_order.append(order)

data_to_save = np.column_stack((cflow_id, cflow_order))
np.savetxt('cflow_order.csv', data_to_save, fmt='%.0f', delimiter=',', comments='')
