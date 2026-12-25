#!/bin/bash
# Prepares a GitHub machine: the given Ubuntu packages, plus a checked copy of Prometheus.
set -e
sudo apt-get update -q > /dev/null
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends "$@" > /dev/null
file=prometheus-$PROMETHEUS_VERSION.linux-amd64
curl -fsSL -o /tmp/p.tar.gz "https://github.com/prometheus/prometheus/releases/download/v$PROMETHEUS_VERSION/$file.tar.gz"
echo "$PROMETHEUS_SHA256  /tmp/p.tar.gz" | sha256sum -c
sudo mkdir -p /opt/prometheus
sudo tar -xzf /tmp/p.tar.gz -C /opt/prometheus --strip-components=1
sudo sysctl -q vm.mmap_rnd_bits=28  # g++ 13's race detector can't start with this system's default
