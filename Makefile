CXX ?= g++
CPPFLAGS += -Iinclude
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wpedantic
ABC ?= abc
MAXSAT_SOLVER ?= .tools/open-wbo/open-wbo_release

SOURCES = src/aig.cpp src/abc_converter.cpp
HEADERS = include/aig.hpp include/abc_converter.hpp
MAXSAT_SOURCES = src/maxsat_formula.cpp src/maxsat_solver.cpp
CNF_SOURCES = src/aig_cnf.cpp
MATCHING_SOURCES = src/aig_support.cpp src/sat_solver.cpp src/matching_formula.cpp src/matching.cpp src/contest_input.cpp
MATCHING_HEADERS = include/aig_support.hpp include/sat.hpp include/matching.hpp include/contest_input.hpp include/temporary_directory.hpp
MINISAT ?= .tools/minisat

.PHONY: all test test-maxsat test-aig-cnf test-matching install-maxsat

all: build/circuit_to_aig build/bmatch

build:
	mkdir -p build

build/circuit_to_aig: src/circuit_to_aig.cpp $(SOURCES) $(HEADERS) | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/circuit_to_aig.cpp $(SOURCES) -o $@

build/bmatch: src/main.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) $(MATCHING_SOURCES) $(HEADERS) $(MATCHING_HEADERS) include/maxsat.hpp include/aig_cnf.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/main.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) $(MATCHING_SOURCES) -pthread -o $@

build/test_maxsat: tests/test_maxsat.cpp $(MAXSAT_SOURCES) include/maxsat.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/test_maxsat.cpp $(MAXSAT_SOURCES) -pthread -o $@

build/test_aig: tests/test_aig.cpp $(SOURCES) $(HEADERS) | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/test_aig.cpp $(SOURCES) -o $@

build/test_aig_cnf: tests/test_aig_cnf.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) $(HEADERS) include/maxsat.hpp include/aig_cnf.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/test_aig_cnf.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) -pthread -o $@

build/test_matching: tests/test_matching.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) $(MATCHING_SOURCES) $(HEADERS) $(MATCHING_HEADERS) include/maxsat.hpp include/aig_cnf.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/test_matching.cpp $(SOURCES) $(MAXSAT_SOURCES) $(CNF_SOURCES) $(MATCHING_SOURCES) -pthread -o $@

test: build/test_aig build/test_maxsat build/test_aig_cnf build/test_matching
	./build/test_aig "$(ABC)" .
	./build/test_maxsat "$(MAXSAT_SOLVER)"
	./build/test_aig_cnf "$(ABC)" "$(MAXSAT_SOLVER)" .
	./build/test_matching "$(MAXSAT_SOLVER)" "$(MINISAT)"

test-matching: build/test_matching
	./build/test_matching "$(MAXSAT_SOLVER)" "$(MINISAT)"

test-aig-cnf: build/test_aig_cnf
	./build/test_aig_cnf "$(ABC)" "$(MAXSAT_SOLVER)" .

test-maxsat: build/test_maxsat
	./build/test_maxsat "$(MAXSAT_SOLVER)"

install-maxsat:
	bash tools/install_maxsat.sh
