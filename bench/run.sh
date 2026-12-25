#!/bin/bash
# Builds and runs every measurement against the newest prometheus-cpp we've tested. Usage: bench/run.sh <output folder>
# Needs g++, cmake, git, python3, zlib1g-dev and librocksdb-dev.
set -e
mkdir -p "$1"; out=$(cd "$1" && pwd); cd "$(dirname "$0")/.."
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
git init -q "$work/src"
git -C "$work/src" fetch -q --depth 1 https://github.com/jupp0r/prometheus-cpp.git 66b615591d17808437fc1ed8a6b6624fdc34b77e
git -C "$work/src" checkout -q FETCH_HEAD
cmake -S "$work/src" -B "$work/b" -DCMAKE_BUILD_TYPE=Release -DENABLE_PULL=OFF -DENABLE_PUSH=OFF -DENABLE_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$work/pc" > /dev/null
cmake --build "$work/b" -j4 > /dev/null; cmake --install "$work/b" > /dev/null
build() { g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Ibench -I"$work/pc/include" "$1" -o "$work/$2" "${@:3}" "$work/pc/lib/libprometheus-cpp-core.a" -pthread; }
build bench/step_bench.cc steps; build bench/cost_bench.cc cost; build bench/tail_bench.cc tail
build bench/scrape_bench.cc scrape -lz; build bench/record_bench.cc record; build examples/rocksdb/read_bench.cc reads -lrocksdb
{ lscpu | grep -E "Model name|^CPU\(s\)|Thread|L1d|L2|L3"; g++ --version | head -1; } > "$out/machine.txt"
for b in steps cost scrape tail; do "$work/$b" > "$out/$b.txt"; done
"$work/record" "${BLOCKS:-20}" > "$out/record.csv"; python3 bench/summary.py "$out/record.csv" > "$out/record.txt"
"$work/reads" "$work/db" "${BLOCKS:-20}" > "$out/reads.csv"; python3 bench/summary.py "$out/reads.csv" > "$out/reads.txt"
tail -n +1 "$out"/*.txt
