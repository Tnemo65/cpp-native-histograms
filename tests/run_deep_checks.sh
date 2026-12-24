#!/bin/bash
# Slower checks. Run tests/run_checks.sh first, because this reuses its build.
#  1. Memory, undefined-behaviour and race detectors, for the core and the add-on.
#  2. Copies of the library broken on purpose. The Go comparison must reject every one.
set -e
cd "$(dirname "$0")/.."
build=${BUILD:-$HOME/build}
prometheus=${PROMETHEUS:-/opt/prometheus/prometheus}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sub() { python3 - "$work/$1/native_histogram.h" "$2" "$3" <<'P'
import sys
path, old, new = sys.argv[1:]
s = open(path).read(); assert s.count(old) == 1, 'the line to break has changed: ' + old
open(path, 'w').write(s.replace(old, new))
P
}
for b in calculated_limits limit_goes_up skips_merge_near_zero; do cp -r include "$work/$b"; done
python3 -c "print('\n'.join((2**(i/256-1)).hex()+',' for i in range(256)))" > "$work/calculated_limits/nh_bounds.inc"
sub limit_goes_up 'kBounds[mid * step] < frac' 'kBounds[mid * step] <= frac'
sub skips_merge_near_zero '++s_.zero_count;' '{ ++s_.zero_count; return; }'
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=address,undefined -fno-sanitize-recover=all tests/encode_cases.cc -o "$work/asan" & jobs="$!"
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=thread tests/threads_test.cc -o "$work/tsan" -pthread & jobs="$jobs $!"
for b in calculated_limits limit_goes_up skips_merge_near_zero; do
  g++ -std=c++17 -O2 -I"$work/$b" tests/encode_cases.cc -o "$work/run_$b" & jobs="$jobs $!"
done
for j in $jobs; do wait "$j"; done
failed=0
echo "== Threads, with the race detector on"; "$work/tsan" || failed=1
echo; echo "== Go comparison, with memory and undefined-behaviour checks on"
"$build/compare_go" "$work/asan" > "$work/out" 2>&1 || failed=1; tail -6 "$work/out"
for b in calculated_limits limit_goes_up skips_merge_near_zero; do
  echo; echo "== Broken on purpose: $b"
  if "$build/compare_go" "$work/run_$b" > "$work/out" 2>&1; then echo "NOT CAUGHT"; failed=1
  else grep -q "^RESULT: FAILED" "$work/out" || failed=1; grep -E "cases, [1-9][0-9]* different" "$work/out"; echo "caught"; fi
done
echo; echo "== Broken on purpose: bucket limits sent with 17 digits"
cp -r include "$work/digits"
python3 - "$work/digits/nh_prometheus_cpp.h" <<'P'
import sys
s = open(sys.argv[1]).read(); old = 'if (!std::isfinite(v)) return v;'; assert s.count(old) == 1
open(sys.argv[1], 'w').write(s.replace(old, 'return v;'))
P
libs="-lprometheus-cpp-pull -lprometheus-cpp-core -lcivetweb-cpp -lcivetweb -lz -pthread"
g++ -std=c++17 -w -I"$work/digits" tests/beside_server.cc -o "$work/beside_digits" $libs & jobs="$!"
g++ -std=c++17 -g -Iinclude -fsanitize=address,undefined tests/beside_server.cc -o "$work/beside_asan" $libs & jobs="$jobs $!"
cp -r include "$work/no_lock"
python3 - "$work/no_lock/nh_prometheus_cpp.h" <<'P'
import sys
s = open(sys.argv[1]).read(); old = 'std::lock_guard<std::mutex> lock(mutex_);\n        std::vector<std::pair<Labels, Snapshot>> all;'; assert s.count(old) == 1
open(sys.argv[1], 'w').write(s.replace(old, old.split('\n')[1]))
P
g++ -std=c++17 -g -O1 -I"$work/no_lock" -fsanitize=thread tests/addon_threads_test.cc -o "$work/addon_no_lock" -lprometheus-cpp-core -pthread & jobs="$jobs $!"
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=thread tests/addon_threads_test.cc -o "$work/addon_tsan" -lprometheus-cpp-core -pthread & jobs="$jobs $!"
for j in $jobs; do wait "$j"; done
if python3 tests/check_beside.py "$work/beside_digits" "$prometheus" > "$work/out"; then echo "NOT CAUGHT"; failed=1
else grep -E "^FAIL" "$work/out"; echo "caught"; fi
echo; echo "== Beside prometheus-cpp, with memory and undefined-behaviour checks on"
python3 tests/check_beside.py "$work/beside_asan" "$prometheus" > "$work/out" || failed=1; tail -1 "$work/out"
echo; echo "== Add-on: recording, adding and scraping at once, with the race detector on"
"$work/addon_tsan" || failed=1
echo; echo "== Broken on purpose: a scrape doesn't take the lock"
if timeout 60 "$work/addon_no_lock" > "$work/out" 2>&1; then echo "NOT CAUGHT"; failed=1
else grep -m1 -oE "SUMMARY: ThreadSanitizer: (SEGV|data race|heap-use-after-free)" "$work/out" || failed=1; echo "caught"; fi  # it usually crashes
echo; [ $failed = 0 ] && echo "RESULT: all deep checks passed" || echo "RESULT: FAILED"
exit $failed
