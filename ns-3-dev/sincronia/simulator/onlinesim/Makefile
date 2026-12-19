# Sincronia online flow-level simulator (used to derive Sincronia flow orderings
# that ns-3 replays as pFabric priorities, test_type 6).
# Needs Gurobi (free academic licences at gurobi.com). Point GUROBI_HOME at the
# platform directory that contains include/ and lib/, and GUROBI_VER at the
# library suffix (gurobi100 -> 100, gurobi110 -> 110).
#   make GUROBI_HOME=/opt/gurobi1101/linux64 GUROBI_VER=110
GUROBI_HOME ?= /Library/gurobi1003/macos_universal2
GUROBI_VER  ?= 100
OBJS = main.o coflow.o flow.o scheduler.o ports.o primal_dual.o onlinescheduler.o
CXX ?= clang++
CXXFLAGS += -O2 -std=c++17 -I$(GUROBI_HOME)/include
LFLAGS = -L$(GUROBI_HOME)/lib -lgurobi_c++ -lgurobi$(GUROBI_VER)

all : onlinesim

onlinesim : $(OBJS)
	$(CXX) -o onlinesim $(OBJS) $(LFLAGS)

%.o : %.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -f *.o onlinesim
