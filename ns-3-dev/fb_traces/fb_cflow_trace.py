import math
import numpy as np
import matplotlib.pyplot as plt
import sys
import glob
import os
import csv
from scipy.stats import gaussian_kde
from scipy.interpolate import PchipInterpolator

link_rate = 50
nnodes = 150
ff = True

debug = 1

import os
file = os.path.join(os.path.dirname(os.path.abspath(__file__)), "FB2010-1Hr-150-0.txt")  # the FB coflow benchmark trace next to this script

filed = open(file, "r+")
value = filed.readlines()
maxbid_data = []

fline = value[0]
nports = int(fline.split(' ')[0])
num_cflows = int(fline.split(' ')[1])
tprev = 0
tprev_n = 0

scale = link_rate/10

f = open("fb_cflow_trace.txt", "w") 
f.write(str(num_cflows))
f.write("\n")

for line in value[1:]:
  cfid = int(line.split(' ')[0])
  print(cfid)
  tarr = float(line.split(' ')[1])
  # Todo set tarr correctly
  newt = tprev_n + (tarr - tprev)/scale
  tprev = tarr
  tprev_n = newt
  nmap = int(line.split(' ')[2])
  nred = int(line.split(' ')[3+nmap])
  nflows = nmap*nred
  f.write(str(cfid))
  f.write(" ")
  f.write(str(newt))
  f.write(" ")
  f.write(str(nflows))
  f.write(" ")
  for k in range(nmap):
    src = int(line.split(' ')[3+k])
    for j in range(nred):
      dst_str = line.split(' ')[4+nmap+j]
      dst = int(dst_str.split(':')[0])
      dat = float(dst_str.split(':')[1])/nmap
      f.write(str(src))
      f.write(" ")
      f.write(str(dst))
      f.write(" ")
      f.write(str(dat))
      f.write(" ")
  f.write("\n")
      
f.close()
