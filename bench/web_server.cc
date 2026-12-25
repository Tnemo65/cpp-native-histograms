// The server for web_bench.py: 1,000 histograms behind prometheus-cpp's web endpoint, and the same behind ours.
// Usage: web_server <port of prometheus::Exposer> <port of ours, same registry> <port of ours, native> <port of ours, native + ordinary>
#include <prometheus/exposer.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <cstdio>
#include <random>

#include "nh_exposer.h"

int main(int, char** argv) {
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};
    const std::string address = "127.0.0.1:";
    auto registry = std::make_shared<prometheus::Registry>();
    auto& theirs = prometheus::BuildHistogram().Name("request_seconds").Help("Request latency.").Register(*registry);
    auto native = std::make_shared<nh::HistogramFamily>("request_seconds", "Request latency.");
    auto both = std::make_shared<nh::HistogramFamily>("request_seconds", "Request latency.");
    std::mt19937_64 rng(1);
    for (int i = 0; i < 1000; ++i) {
        const prometheus::Labels labels = {{"method", i % 2 ? "GET" : "POST"}, {"path", "/api/v1/item/" + std::to_string(i)}};
        auto& a = theirs.Add(labels, eleven);
        auto& b = native->Add(labels);
        auto& c = both->Add(labels, eleven);
        std::lognormal_distribution<double> seconds(std::log(0.001 * (1 + i % 50)), 0.4);
        for (int k = 0; k < 1000; ++k) { const double v = seconds(rng); a.Observe(v); b.Observe(v); c.Observe(v); }
    }
    prometheus::Exposer exposer(address + argv[1]);
    exposer.RegisterCollectable(registry);
    nh::Exposer same(address + argv[2]), only_native(address + argv[3]), with_ordinary(address + argv[4]);
    same.RegisterCollectable(registry);
    only_native.RegisterCollectable(native);
    with_ordinary.RegisterCollectable(both);
    std::puts("ready");
    std::fflush(stdout);
    std::getchar();  // runs until its input is closed
}
