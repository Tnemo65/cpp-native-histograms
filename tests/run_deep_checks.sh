#!/bin/bash
# Slower checks. Run tests/run_checks.sh first, because this reuses its build.
#  1. Memory, undefined-behaviour and race detectors, for the core and the add-on.
#  2. Copies of the library broken on purpose. The tests must reject every one.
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
broken_buckets="calculated_limits limit_goes_up skips_merge_near_zero skips_merge_when_usual ignores_zero_range ordinary_goes_up"
for b in $broken_buckets; do cp -r include "$work/$b"; done
python3 -c "print('\n'.join((2**(i/256-1)).hex()+',' for i in range(256)))" > "$work/calculated_limits/nh_bounds.inc"
sub limit_goes_up 'kInCell - (limit[k] & kInCell)' 'kInCell + 1 - (limit[k] & kInCell)'
sub skips_merge_near_zero '++c.zero_count;' '{ ++c.zero_count; return; }'
sub skips_merge_when_usual 'c.used <= max_buckets_' 'true'
sub ignores_zero_range 'v > zero_threshold_ && count' 'v > 0 && count'
sub ordinary_goes_up 'two < Two{v, v}' 'two <= Two{v, v}'
broken_copies="forgets_first_copy mixes_resolutions copies_too_eagerly lock_without_order"
for b in $broken_copies; do cp -r include "$work/$b"; done
sub forgets_first_copy 'AddTo(s, positive, negative, first_);' ''
sub mixes_resolutions 'its_positive.AddTo(positive, schema - s.schema);' 'its_positive.AddTo(positive, 0);'
sub copies_too_eagerly 'now - c.counting_since < std::chrono::milliseconds(2)' 'true'
sub lock_without_order 'held_.store(false, std::memory_order_release)' 'held_.store(false, std::memory_order_relaxed)'
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=address,undefined -fno-sanitize-recover=all tests/encode_cases.cc -o "$work/asan" & jobs="$!"
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=thread tests/threads_test.cc -o "$work/tsan" -pthread & jobs="$jobs $!"
for b in $broken_buckets; do
  g++ -std=c++17 -O2 -I"$work/$b" tests/encode_cases.cc -o "$work/run_$b" & jobs="$jobs $!"
done
for j in $jobs; do wait "$j"; done
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=thread tests/copies_test.cc -o "$work/copies_tsan" -pthread & jobs="$!"
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=address,undefined -fno-sanitize-recover=all tests/copies_test.cc -o "$work/copies_asan" -pthread & jobs="$jobs $!"
for b in $broken_copies; do
  flags=-O2; [ $b = lock_without_order ] && flags="-O1 -g -fsanitize=thread"
  g++ -std=c++17 $flags -I"$work/$b" tests/copies_test.cc -o "$work/run_$b" -pthread & jobs="$jobs $!"
done
for j in $jobs; do wait "$j"; done
failed=0
echo "== Several copies of the counters, with the race detector on"; TSAN_OPTIONS=halt_on_error=1 "$work/copies_tsan" || failed=1
echo; echo "== Several copies, with memory and undefined-behaviour checks on"; "$work/copies_asan" || failed=1
for b in $broken_copies; do
  echo; echo "== Broken on purpose: $b"
  if TSAN_OPTIONS=halt_on_error=1 timeout 60 "$work/run_$b" > "$work/out" 2>&1; then echo "NOT CAUGHT"; failed=1
  else grep -m3 -E "^FAIL|SUMMARY: ThreadSanitizer: data race" "$work/out" | cut -c1-90 || failed=1; echo "caught"; fi
done
echo
echo "== Threads, with the race detector on"; "$work/tsan" || failed=1
echo; echo "== Go comparison, with memory and undefined-behaviour checks on"
"$build/compare_go" "$work/asan" > "$work/out" 2>&1 || failed=1; tail -6 "$work/out"
echo; echo "== The newest Go client (v1.25.0), as well as the one the normal checks use"
cp -r tests/compare_go "$work/newest_go"
(cd "$work/newest_go" && export GOTOOLCHAIN=auto GOFLAGS=-mod=mod && go get github.com/prometheus/client_golang@v1.25.0 && go build -buildvcs=false -o "$work/compare_newest_go" .) > "$work/out" 2>&1 \
  && "$work/compare_newest_go" "$build/encode_cases" > "$work/out" 2>&1 || failed=1
tail -6 "$work/out"
for b in $broken_buckets; do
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
g++ -std=c++17 -w -I"$work/digits" -DNH_GZIP tests/beside_server.cc -o "$work/beside_digits" $libs & jobs="$!"
g++ -std=c++17 -g -Iinclude -fsanitize=address,undefined -DNH_GZIP tests/beside_server.cc -o "$work/beside_asan" $libs & jobs="$jobs $!"
cp -r include "$work/no_lock"
python3 - "$work/no_lock/nh_prometheus_cpp.h" <<'P'
import sys
s = open(sys.argv[1]).read(); old = 'std::lock_guard<std::mutex> lock(mutex_);\n            for (const auto& entry'; assert s.count(old) == 1
open(sys.argv[1], 'w').write(s.replace(old, old.split('\n')[1]))
P
g++ -std=c++17 -g -O1 -I"$work/no_lock" -fsanitize=thread tests/addon_threads_test.cc -o "$work/addon_no_lock" -lprometheus-cpp-core -pthread & jobs="$jobs $!"
cp -r include "$work/remove_early"
python3 - "$work/remove_early/nh_prometheus_cpp.h" <<'P'
import sys
s = open(sys.argv[1]).read(); old = 'std::lock_guard<std::shared_mutex> no_scrape(removal_);'; assert s.count(old) == 1
open(sys.argv[1], 'w').write(s.replace(old, ''))
P
g++ -std=c++17 -g -O1 -I"$work/remove_early" -fsanitize=thread tests/addon_threads_test.cc -o "$work/addon_remove_early" -lprometheus-cpp-core -pthread & jobs="$jobs $!"
g++ -std=c++17 -g -O1 -Iinclude -fsanitize=thread tests/addon_threads_test.cc -o "$work/addon_tsan" -lprometheus-cpp-core -pthread & jobs="$jobs $!"
for j in $jobs; do wait "$j"; done
if python3 tests/check_beside.py "$work/beside_digits" "$prometheus" > "$work/out"; then echo "NOT CAUGHT"; failed=1
else grep -E "^FAIL" "$work/out"; echo "caught"; fi
echo; echo "== Beside prometheus-cpp, with memory and undefined-behaviour checks on"
python3 tests/check_beside.py "$work/beside_asan" "$prometheus" > "$work/out" || failed=1; tail -1 "$work/out"
echo; echo "== Add-on: recording, adding, removing and scraping at once, with the race detector on"
"$work/addon_tsan" || failed=1
caught_by_race_detector() {  # it usually crashes
  echo; echo "== Broken on purpose: $2"
  if timeout 60 "$work/$1" > "$work/out" 2>&1; then echo "NOT CAUGHT"; failed=1
  elif grep -m1 -oE "SUMMARY: ThreadSanitizer: (SEGV|data race|heap-use-after-free)" "$work/out"; then echo "caught"
  else echo "NOT CAUGHT"; failed=1; fi
}
caught_by_race_detector addon_no_lock "a scrape doesn't take the lock"
caught_by_race_detector addon_remove_early "removing a series doesn't wait for the scrape"
echo; [ $failed = 0 ] && echo "RESULT: all deep checks passed" || echo "RESULT: FAILED"
exit $failed
