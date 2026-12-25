// Test helper for check_beside.py: one prometheus-cpp registry and one native histogram family, served twice.
// Usage: beside_server <port for our endpoint> <port for the ordinary prometheus-cpp endpoint>
#include <prometheus/counter.h>
#include <prometheus/exposer.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>
#include <prometheus/summary.h>

#include <cstdio>
#include <limits>

#define NH_GZIP
#include "nh_exposer.h"

int main(int, char** argv) {
    const std::string address = "127.0.0.1:";
    auto registry = std::make_shared<prometheus::Registry>();
    auto& requests = prometheus::BuildCounter().Name("app_requests_total").Help("Requests.").Register(*registry);
    requests.Add({{"path", "/caf\u00e9 \"x\"\\\n"}, {"method", "GET"}}).Increment(12345);
    requests.Add({{"path", "/"}, {"method", "POST"}}).Increment(0.1);
    auto& gauge = prometheus::BuildGauge().Name("app_gauge").Help("").Register(*registry);
    gauge.Add({{"kind", "negative"}}).Set(-2.5);
    gauge.Add({{"kind", "infinite"}}).Set(std::numeric_limits<double>::infinity());
    gauge.Add({{"kind", "nan"}}).Set(std::numeric_limits<double>::quiet_NaN());
    auto& summary = prometheus::BuildSummary().Name("app_summary").Help("A summary.").Register(*registry)
        .Add({}, prometheus::Summary::Quantiles{{0.5, 0.05}, {0.1 * 3, 0.01}});
    auto& old_histogram = prometheus::BuildHistogram().Name("app_old_seconds").Help("An existing histogram.").Register(*registry)
        .Add({{"path", "/"}}, prometheus::Histogram::BucketBoundaries{0.1, 0.1 * 3, 1});  // 0.1 * 3 needs 17 digits

    // The only new lines an app needs: a family, a histogram, and registering it below.
    auto latency = std::make_shared<nh::HistogramFamily>("app_latency_seconds", "A switched histogram.");
    auto& histogram = latency->Add({{"path", "/"}}, {0.1, 0.1 * 3, 1});

    for (int i = 1; i <= 1000; ++i) {
        for (double v : {i * 0.002}) { summary.Observe(v); old_histogram.Observe(v); histogram.Observe(v); }
    }

    nh::Exposer ours(address + argv[1]);
    ours.RegisterCollectable(registry);
    ours.RegisterCollectable(latency);
    prometheus::Exposer ordinary(address + argv[2]);
    ordinary.RegisterCollectable(registry);
    ordinary.RegisterCollectable(latency);
    std::puts("ready");
    std::fflush(stdout);
    std::getchar();  // runs until its input is closed
}
