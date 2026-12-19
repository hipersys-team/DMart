# Facebook coflow trace (optional replay mode)

`FB2010-1Hr-150-0.txt` is the one-hour, 150-rack Facebook MapReduce coflow
benchmark trace (Chowdhury et al., coflow-benchmark). It is **not** used by
any paper figure; the coflow results (Fig 13, Fig 15) use the simulator's
synthetic coflows (`--cl` fraction, random concurrent flows, Uniform sizes).

`fb_trace_gen_cflow_arrv.py <load> [max_coflows]` rescales the trace to a
target load on the 144-host topology and writes `coflow_arrv.txt` in the
current directory; `scratch/market-simulator-fattree-coflow-trace.cc`
(driven by `run_coflow_trace.sh`) replays it. The full trace expands to about
660k flows, which exceeds the simulator's 16-bit per-flow port space, so use
`max_coflows` (a few hundred) when replaying.

`fb_cflow_trace.py` is the older converter that writes `fb_cflow_trace.txt`
(per-pair sizes with the even-split convention) for exploratory runs; it is
kept for reference only.
