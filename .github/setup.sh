#!/bin/bash
# Prepares a GitHub machine: the given Ubuntu packages, plus a checked copy of Prometheus.
set -e
sudo apt-get update -q > /dev/null
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends "$@" > /dev/null
version=3.17.0
if [ "$(uname -m)" = aarch64 ]; then arch=arm64 sum=149efa3659ecb9b656f49ed1c3f6527e5d069730a0f7f54e072afa8f2377ae04
else arch=amd64 sum=9a73a05033c76ccec9dba2285eabdd897d347186908fa79417356f915fdb9427; fi
file=prometheus-$version.linux-$arch
curl -fsSL -o /tmp/p.tar.gz "https://github.com/prometheus/prometheus/releases/download/v$version/$file.tar.gz"
echo "$sum  /tmp/p.tar.gz" | sha256sum -c
sudo mkdir -p /opt/prometheus
sudo tar -xzf /tmp/p.tar.gz -C /opt/prometheus --strip-components=1
sudo sysctl -q vm.mmap_rnd_bits=28  # g++ 13's race detector can't start with this system's default
