#!/bin/bash
# Builds the three copies of weakforced that check.py compares. Takes about 10 minutes.
# Usage: build.sh <empty work folder>    Then run the command it prints.
# Each compile job can need close to 1 GB of memory. JOBS=4 is safer than the default 8 on a small machine.
#
# On Ubuntu 24.04, install these first:
#   autoconf automake libtool pkgconf g++ cmake make git protobuf-compiler prometheus-cpp-dev libboost-dev
#   libboost-date-time-dev libboost-regex-dev libboost-system-dev libboost-filesystem-dev libboost-thread-dev
#   libcurl4-openssl-dev libgetdns-dev libhiredis-dev libmaxminddb-dev libprotobuf-dev libreadline-dev libssl-dev
#   libsodium-dev libsystemd-dev libyaml-cpp-dev libjsoncpp-dev uuid-dev libluajit-5.1-dev libldap-dev libedit-dev zlib1g-dev
set -e
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"; cd "$1"; work=$PWD; jobs=${JOBS:-8}
deps=${DEPS:-$work/deps}  # set DEPS to reuse a drogon you already installed
if [ ! -f "$deps/lib/libdrogon.a" ]; then
  git clone -q --depth 1 -b v1.9.1 --recurse-submodules --shallow-submodules https://github.com/drogonframework/drogon.git
  cmake -S drogon -B drogon/_build -DCMAKE_INSTALL_PREFIX="$deps" -DBUILD_REDIS=OFF -DBUILD_ORM=OFF -DBUILD_EXAMPLES=OFF \
    -DBUILD_CTL=OFF -DCMAKE_BUILD_TYPE=Release > drogon.log
  cmake --build drogon/_build -j"$jobs" >> drogon.log 2>&1
  cmake --install drogon/_build >> drogon.log
fi
git init -q original
git -C original fetch -q --depth 1 https://github.com/PowerDNS/weakforced.git 50fa74b4a4883c42a14ff68a30ecefcfc86a45d2
git -C original checkout -q FETCH_HEAD
cp -r original switched
cp "$here"/../../include/{native_histogram.h,nh_bounds.inc,nh_prometheus_cpp.h} switched/common/
patch -s -d switched -p1 < "$here/change.patch"
patch -s -d switched -p1 < "$here/log_values.patch"   # for testing only
cp -r switched doubling
patch -s -d doubling -p1 < "$here/doubling_buckets.patch"
# Each copy needs its own configure: the settings contain full paths, so a copied build would link the first one's code.
export LIBRARY_PATH="$deps/lib" CXXFLAGS="-O2 -g0" HAVE_ASCIIDOCTOR=/bin/true
build() (
  cd "$1"
  autoreconf -i && ./configure --with-luajit --with-libdrogon="$deps" --disable-trackalert &&
  make -C ext -j"$jobs" && make -C common -j"$jobs" && make -C wforce -j"$jobs"
)
for copy in original switched doubling; do  # one at a time, to keep memory use down
  build "$copy" > "$copy.log" 2>&1 || { tail -5 "$copy.log"; echo "building $copy failed, see $work/$copy.log"; exit 1; }
  echo "built $copy"
done
echo "Built. Now run:"
echo "python3 $here/check.py /opt/prometheus/prometheus $work/original $work/switched $work/doubling"
