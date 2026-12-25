#!/bin/bash
# Builds and runs every measurement against the newest prometheus-cpp we've tested. Usage: bench/run.sh <output folder>
# Needs g++, cmake, git, python3, zlib1g-dev, libcivetweb-dev, civetweb and librocksdb-dev.
set -e
mkdir -p "$1"; out=$(cd "$1" && pwd); cd "$(dirname "$0")/.."
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
git init -q "$work/src"
git -C "$work/src" fetch -q --depth 1 https://github.com/jupp0r/prometheus-cpp.git 66b615591d17808437fc1ed8a6b6624fdc34b77e
git -C "$work/src" checkout -q FETCH_HEAD
cmake -S "$work/src" -B "$work/b" -DCMAKE_BUILD_TYPE=Release -DENABLE_PULL=ON -DUSE_THIRDPARTY_LIBRARIES=OFF -DENABLE_PUSH=OFF -DENABLE_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$work/pc" > /dev/null
cmake --build "$work/b" -j4 > /dev/null; cmake --install "$work/b" > /dev/null
# The library with one design choice changed, to see what that choice is worth.
variant() {
  mkdir "$work/$1"; cp include/nh_bounds.inc "$work/$1/"
  python3 - "$work/$1/native_histogram.h" "nh_$1" "$2" "$3" <<'P'
import sys
path, name, old, new = sys.argv[1:]
s = open('include/native_histogram.h').read(); assert s.count(old) == 1, old
open(path, 'w').write(s.replace(old, new).replace('namespace nh {', f'namespace {name} {{'))
P
}
variant by_thread 'cpu >= 0 ? static_cast<unsigned>(cpu) : ThreadNumber()' '[] { static std::atomic<unsigned> next{0}; thread_local const unsigned n = next.fetch_add(1); return n; }()'
variant by_call '#define NH_READ_CPU' ''
variant eager 'now - c.counting_since < std::chrono::milliseconds(2)' 'true'
variant arm_call 'getauxval(AT_HWCAP) & HWCAP_ATOMICS' 'false'
variant lse '#pragma once' '#pragma once'  # the same code, compiled for ARM processors from 2017 on
# The library before a bucket could be found with one look.
git fetch -q --depth 1 origin c82dba5ab82c7168d358e0ee6b4bfa5e8eabc77e
mkdir "$work/before"; cp include/nh_bounds.inc "$work/before/"
git show FETCH_HEAD:include/native_histogram.h | sed 's/^namespace nh {/namespace nh_before {/' > "$work/before/native_histogram.h"
# OpenTelemetry's histogram of the same kind. Only the part that records is built.
otel=$work/otel; git init -q "$otel"
git -C "$otel" fetch -q --depth 1 https://github.com/open-telemetry/opentelemetry-cpp.git 99958859cfc96c1dd98719a3ab38b2463e7ac6ad
git -C "$otel" checkout -q FETCH_HEAD
for f in metrics/aggregation/base2_exponential_histogram_aggregation metrics/aggregation/base2_exponential_histogram_indexer metrics/data/circular_buffer common/global_log_handler; do
  g++ -std=c++17 -O2 -DNDEBUG -I"$otel/api/include" -I"$otel/sdk/include" -c "$otel/sdk/src/$f.cc" -o "$work/$(basename "$f").o"
done
build() { g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Ibench -I"$work" -I"$work/pc/include" "$1" -o "$work/$2" "${@:3}" "$work/pc/lib/libprometheus-cpp-core.a" -pthread; }
build bench/step_bench.cc steps; build bench/cost_bench.cc cost; build bench/tail_bench.cc tail
build bench/scrape_bench.cc scrape -lz; build bench/record_bench.cc record -DHAVE_OTEL -isystem "$otel/api/include" -isystem "$otel/sdk/include" "$work"/*.o; build examples/rocksdb/read_bench.cc reads -lrocksdb
build bench/web_server.cc web "$work/pc/lib/libprometheus-cpp-pull.a" "$work/pc/lib/libprometheus-cpp-core.a" -DNH_GZIP -lcivetweb-cpp -lcivetweb -lz
{ lscpu | grep -E "Model name|^CPU\(s\)|Thread|L1d|L2|L3"; g++ --version | head -1; } > "$out/machine.txt"
for b in steps cost scrape tail; do "$work/$b" > "$out/$b.txt"; done
python3 bench/web_bench.py "$work/web" > "$out/web.txt"
"$work/record" "${BLOCKS:-20}" > "$out/record.csv"; python3 bench/summary.py "$out/record.csv" > "$out/record.txt"
"$work/reads" "$work/db" "${BLOCKS:-20}" > "$out/reads.csv"; python3 bench/summary.py "$out/reads.csv" > "$out/reads.txt"
tail -n +1 "$out"/*.txt
