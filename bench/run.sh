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
variant by_thread 'if (const int cpu = sched_getcpu(); cpu >= 0) return static_cast<unsigned>(cpu) % MostCopies();' ''
variant eager 'now - c.counting_since < std::chrono::milliseconds(2)' 'true'
cp -r include "$work/two_writes"
sed -i 's/mg_write(connection, reply.data(), reply.size());/mg_write(connection, reply.data(), reply.size() - r.body.size()); mg_write(connection, r.body.data(), r.body.size());/' "$work/two_writes/nh_exposer.h"
grep -q 'reply.size() - r.body' "$work/two_writes/nh_exposer.h"
build() { g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Ibench -I"$work" -I"$work/pc/include" "$1" -o "$work/$2" "${@:3}" "$work/pc/lib/libprometheus-cpp-core.a" -pthread; }
build bench/step_bench.cc steps; build bench/cost_bench.cc cost; build bench/tail_bench.cc tail
build bench/scrape_bench.cc scrape -lz; build bench/record_bench.cc record; build examples/rocksdb/read_bench.cc reads -lrocksdb
for w in include "$work/two_writes"; do
  g++ -std=c++17 -O2 -DNH_GZIP -I"$w" -I"$work/pc/include" bench/web_server.cc -o "$work/web_$(basename "$w")" \
    "$work/pc/lib/libprometheus-cpp-pull.a" "$work/pc/lib/libprometheus-cpp-core.a" -lcivetweb-cpp -lcivetweb -lz -pthread
done
{ lscpu | grep -E "Model name|^CPU\(s\)|Thread|L1d|L2|L3"; g++ --version | head -1; } > "$out/machine.txt"
for b in steps cost scrape tail; do "$work/$b" > "$out/$b.txt"; done
python3 bench/web_bench.py "$work/web_include" "$work/web_two_writes" > "$out/web.txt"
"$work/record" "${BLOCKS:-20}" > "$out/record.csv"; python3 bench/summary.py "$out/record.csv" > "$out/record.txt"
"$work/reads" "$work/db" "${BLOCKS:-20}" > "$out/reads.csv"; python3 bench/summary.py "$out/reads.csv" > "$out/reads.txt"
tail -n +1 "$out"/*.txt
