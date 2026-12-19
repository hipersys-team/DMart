#!/bin/bash
make clean
make all > testi.txt
#bash generate_trace.sh 2000 0.9
file="output.txt"
./onlinesim cflow_trace.txt "${file}" 8 > output.log
python3 extract_order.py "${file}"
mv cflow_order.csv ../../../
python3 perf_meas.py "${file}" flowtype_trace.txt
