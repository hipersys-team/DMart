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
st = 0
end = 0
cfct = []
idd = 0
fct = 0
oracle = 0
avg_cfct = 0
avg_norm_cfct = 0
for line in lines:
  st = float(line.split(' ')[-2])
  end = float(line.split(' ')[-1])
  idd = int(line.split(' ')[0])
  oracle = 1000.0*float(line.split(' ')[1])
  fct = 1000.0*(end-st)
  #print("Coflow ID : {} , CCT(us) : {}".format(idd, fct))
  avg_cfct += fct
  avg_norm_cfct += fct/oracle
  cfct.append(fct)

avg_cfct = avg_cfct/len(cfct)
avg_norm_cfct = avg_norm_cfct/len(cfct)
#print("Average Coflow FCT : {} , Average normalized CFCT : {}".format(avg_cfct, avg_norm_cfct))
