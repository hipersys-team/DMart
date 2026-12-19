# long.cdf  –  Datacenter long-flow size distribution
#
# Heavy-tailed distribution representative of datacenter workloads
# (inspired by FB2010, pFabric, and DCTCP measurement papers).
#
# Format: <size_bytes>  <cumulative_probability>
#
# Mean ≈ 1.3 MB  (dominated by large flows)
# Most flows are small (mice) but most bytes come from large flows (elephants).
#
# size_bytes    cum_prob
1024            0.10
4096            0.20
16384           0.30
65536           0.45
131072          0.55
262144          0.63
524288          0.70
1048576         0.78
2097152         0.84
4194304         0.89
8388608         0.93
16777216        0.96
33554432        0.98
67108864        0.99
134217728       0.995
268435456       1.00
