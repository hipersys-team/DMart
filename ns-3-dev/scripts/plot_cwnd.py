import math
import numpy as np
import matplotlib.pyplot as plt
import sys
import glob
import os
import csv

mtu = 1500
nnodes = 0
cwndtraces = []
cwndtimetraces = []
rtttraces = []
rtttimetraces = []
dqratetraces = []
dqratetimetraces = []
tputtraces = []
tput_file = 'results/TputTraces/allnodestput.dat'
max_bw = 100000
niid = []
plst = [11,12,13,14,15]

# glob.glob() return a list of file name with specified pathname
for file in glob.glob('results/cwndTraces/cwnd-*.dat', recursive=True):
  # print the path name of selected files
  print(os.path.join(file))
  filed = open(file, "r+")
  value = filed.readlines()

  for line in value:
     print(line)
     time = float(line.split(' ')[0])
     ni = float(line.split(' ')[2])
     index = 0
     if ni in niid:
       index = niid.index(ni)
     else:
       index = len(niid)
       niid.append(ni)
       cwndtraces.append([])
       rtttraces.append([])
       dqratetraces.append([])
       cwndtimetraces.append([])
       rtttimetraces.append([])
       dqratetimetraces.append([])

     if("CWND:" in line):
       cwnd = float(line.split(' ')[4])
       cwndtraces[index].append(cwnd)
       cwndtimetraces[index].append(time)
     elif ("RTT:" in line):
       rtt = float(line.split(' ')[4])
       rtttraces.append(rtt)
       rtttimetraces.append(time)
     elif ("dq_orate" in line):
       dqrate = float(line.split(' ')[4])
       dqratetraces.append(dqrate)
       dqratetimetraces.append(time)
 

nid_lst = []
tputfiled = open(tput_file, "r+")
lines = tputfiled.readlines()
ind = 0
for line in lines:
  nid = int(line.split(' ')[2])
  tput = min(max_bw, float(line.split(' ')[-1]))
  time = float(line.split(' ')[0])
  if nid not in nid_lst:
    nid_lst.append(nid)
    ind = len(nid_lst) - 1
    tputtraces.append([[],[]])
  else:
    ind = nid_lst.index(nid)
  tputtraces[ind][1].append(tput)
  tputtraces[ind][0].append(time)

print(nid_lst)

plt.figure()
for i in range(len(niid)):
  plt.plot(cwndtimetraces[i], cwndtraces[i], label = "Flow: {0}".format(niid[i]), linewidth=2)
plt.legend()
plt.ylabel("Cwnd (packets)")
plt.xlabel("Time (Sec)")
plt.show()

plt.figure()
for i in range(len(niid)):
  plt.plot(rtttimetraces[i], rtttraces[i], label = "Flow: {0}".format(niid[i]))
plt.legend()
plt.show()

plt.figure()
for i in range(len(niid)):
  plt.plot(dqratetimetraces[i], dqratetraces[i], label = "Flow: {0}".format(niid[i]))
plt.legend()
plt.show()

plt.figure()
for n in range(len(nid_lst)):
  #if(nid_lst[n] in plst): 
  plt.plot(tputtraces[n][0], tputtraces[n][1], label="Snd Node : {0}".format(nid_lst[n]), linewidth=2)
plt.legend()
plt.ylabel("Bandwidth (Mbps)")
plt.xlabel("Time (Sec)")
plt.show()
