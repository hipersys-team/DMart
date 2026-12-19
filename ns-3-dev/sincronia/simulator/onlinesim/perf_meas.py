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
ftype_file = sys.argv[2]

filed = open(file, "r+")
ftiled = open(ftype_file, "r+")

appid = []
ftype = []
dl = []
val = ftiled.readlines()
for lin in val:
  aid = int(lin.split(' ' )[0])
  typ = int(lin.split(' ' )[1])
  ddl = float(lin.split(' ' )[2])
  if aid not in appid:
    appid.append(aid)
    ftype.append(typ)
    dl.append(ddl)

lines = filed.readlines()
st = 0
end = 0
cfct = []
idd = 0
fct = 0
oracle = 0
avg_cfct = 0
avg_norm_cfct = 0

num1 = 0
num2 = 0
num3 = 0

dl_met = 0
pdl_met = 0
avg_fct = 0
avg_nfct = 0

for line in lines:
  st = float(line.split(' ')[-2])
  end = float(line.split(' ')[-1])
  idd = int(line.split(' ')[0])
  oracle = 1000.0*float(line.split(' ')[1])
  fct = 1000.0*(end-st)
  #print("Coflow ID : {} , CCT(us) : {}".format(idd, fct))
  
  ind = appid.index(idd)
  if (ftype[ind] == 1):
    avg_fct += fct
    avg_nfct += fct/oracle
    num1+=1
  elif (ftype[ind] == 2):
    if (fct < dl[ind]):
      dl_met += 1
    num2 += 1
  elif (ftype[ind] == 3):
    avg_cfct += fct
    avg_norm_cfct += fct/oracle
    num3 += 1

  cfct.append(fct)

print("Noted flows : {}".format(num1+num2+num3))
if (num1 > 0):
  avg_fct = avg_fct/num1
  avg_nfct = avg_nfct/num1

else:
  avg_fct = 0
  avg_nfct = 0

if (num2 > 0):
  pdl_met = 100.0*dl_met/num2
else:
  pdl_met = 0

if (num3 > 0):
  avg_cfct = avg_cfct/num3
  avg_norm_cfct = avg_norm_cfct/num3
else:
  avg_cfct = 0
  avg_norm_cfct = 0

print("Noted SRPT flows : {} Average FCT : {} Normalized : {}".format(num1, avg_fct, avg_nfct))
print("Noted deadlime flows : {} Deadlines met : {} Percentage met : {}".format(num2,dl_met, pdl_met))
print("Total coflows : {} Average CCT : {} Normalized : {}".format(num3, avg_cfct, avg_norm_cfct))
