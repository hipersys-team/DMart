# DMart artifact image: Ubuntu 22.04 + toolchain + a built ns-3 tree.
#
#   docker build -t dmart-ae .
#   docker run -it --rm -v $PWD/results:/dmart/experiments/fig12_single_srpt/out dmart-ae
#   (inside)  ./getting_started.sh          # ~20 min smoke test
#             experiments/fig12_single_srpt/run.sh --quick
#
# The build step compiles ns-3 (10-30 min depending on cores). Gurobi (needed
# only to recompute Sincronia flow orderings) is not included; see
# experiments/README.md for the precomputed-ordering fallback.
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive TZ=UTC
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build g++ clang python3 python3-pip python3-dev \
        git rsync bc gawk libgsl-dev pkg-config ca-certificates \
    && rm -rf /var/lib/apt/lists/*
RUN pip3 install --no-cache-dir "numpy<2" scipy matplotlib pandas openpyxl
WORKDIR /dmart
COPY . /dmart
RUN cd ns-3-dev && ./ns3 configure -d default --disable-examples --disable-tests -G Ninja \
    && ./ns3 build -j "$(nproc)" \
    && rm -rf cmake-cache/CMakeFiles/*/*.o
ENV PYTHON=python3 MPLBACKEND=Agg
CMD ["/bin/bash"]
