#!/usr/bin/env bash
# Builds the host test binary from the portable parser core and runs it.
# Run from tests/host (the script cds to its own folder).
set -euo pipefail
cd "$(dirname "$0")"

mkdir -p obj
CXX="${CXX:-g++}"
CXXFLAGS="-std=c++20 -Wall -O1 -I../../src"
$CXX $CXXFLAGS -c ../../src/fnv_save.cpp -o obj/fnv_save.o
$CXX $CXXFLAGS test_main.cpp obj/fnv_save.o -o run_tests
FIXTURE="${1:-$HOME/workspace/user/files/Savegame_0_76wu.dat}"
./run_tests "$FIXTURE"
