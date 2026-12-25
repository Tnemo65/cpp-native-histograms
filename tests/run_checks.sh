#!/bin/bash
# Builds everything and runs every check. Run it inside Ubuntu: bash tests/run_checks.sh
# Needs g++, cmake, go, python3, prometheus-cpp (Ubuntu: prometheus-cpp-dev libcivetweb-dev zlib1g-dev),
# and Prometheus (set PROMETHEUS if it isn't in /opt/prometheus).
set -e
cd "$(dirname "$0")/.."
build=${BUILD:-$HOME/build}
prometheus=${PROMETHEUS:-/opt/prometheus/prometheus}
cmake -S . -B "$build" > /dev/null
cmake --build "$build" > "$build/build.log" 2>&1 || { cat "$build/build.log"; exit 1; }
(cd tests/compare_go && GOTOOLCHAIN=local go build -buildvcs=false -o "$build/compare_go" .)
echo "== 1. Threads: nothing lost, every snapshot adds up"
"$build/threads_test"
"$build/copies_test"
echo; echo "== 2. Same values through our code and the official Go client"
"$build/compare_go" "$build/encode_cases"
echo; echo "== 3. The published bucket numbers"
"$build/expected_test" expected/bucket_index.csv
"$build/ordinary_test"
echo; echo "== 4. A real Prometheus server"
python3 tests/check_prometheus.py "$build/demo_server" "$prometheus"
echo; echo "== 5. Beside prometheus-cpp"
"$build/labels_test"
python3 tests/check_beside.py "$build/beside_server" "$prometheus"
