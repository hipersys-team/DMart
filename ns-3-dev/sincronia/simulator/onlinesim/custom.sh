#!/bin/bash
make clean
make all
#bash generate_trace.sh 2000 0.9
file="output.txt"
./onlinesim cflow_trace_17.txt "${file}" 8 > output.log
python3 extract_order.py "${file}"
python3 extract_fct.py "${file}"
python3 perf_meas.py "${file}" flowtype_trace_17.txt
