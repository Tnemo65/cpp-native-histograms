// Where does the time and size of one scrape go? 1,000 histograms, 1,000 values each.
#include <prometheus/registry.h>
#include <prometheus/histogram.h>
#include <zlib.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>

#include "nh_prometheus_cpp.h"

static double best_ms(const std::function<void()>& f) {  // the least disturbed of 15 runs
    double best = 1e9;
    for (int i = 0; i < 15; ++i) {
        const auto start = std::chrono::steady_clock::now();
        f();
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    return best;
}

int main() {
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};
    constexpr const char* kBinary = "application/vnd.google.protobuf;proto=io.prometheus.client.MetricFamily;encoding=delimited";
    prometheus::Registry registry;
    auto& theirs = prometheus::BuildHistogram().Name("request_seconds").Help("Request latency.").Register(registry);
    nh::HistogramFamily native("request_seconds", "Request latency."), both("request_seconds", "Request latency.");
    std::mt19937_64 rng(1);
    for (int i = 0; i < 1000; ++i) {
        const prometheus::Labels labels = {{"method", i % 2 ? "GET" : "POST"}, {"path", "/api/v1/item/" + std::to_string(i)}};
        auto& a = theirs.Add(labels, eleven);
        auto& b = native.Add(labels);
        auto& c = both.Add(labels, eleven);
        std::lognormal_distribution<double> seconds(std::log(0.001 * (1 + i % 50)), 0.4);
        for (int k = 0; k < 1000; ++k) { const double v = seconds(rng); a.Observe(v); b.Observe(v); c.Observe(v); }
    }
    std::printf("%-30s%10s%12s%12s%14s%12s%14s%14s\n", "1,000 histograms", "time, ms", "size, KB", "packets", "gzipped, KB", "gzip, ms", "fast gz, KB", "fast gz, ms");
    const auto row = [&](const char* name, const char* accept, const prometheus::Collectable* source) {
        std::string body;
        const double ms = best_ms([&] { body = nh::Scrape(accept, {source}).body; });
        const auto zip = [&](int level, std::string& zipped) { return best_ms([&] {
            z_stream z{};
            deflateInit2(&z, level, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            zipped.resize(deflateBound(&z, body.size()));
            z.next_in = reinterpret_cast<Bytef*>(body.data());
            z.avail_in = static_cast<uInt>(body.size());
            z.next_out = reinterpret_cast<Bytef*>(zipped.data());
            z.avail_out = static_cast<uInt>(zipped.size());
            deflate(&z, Z_FINISH);
            zipped.resize(z.total_out);
            deflateEnd(&z);
        }); };
        std::string usual, fast;  // prometheus-cpp uses the usual level
        const double usual_ms = zip(Z_DEFAULT_COMPRESSION, usual), fast_ms = zip(Z_BEST_SPEED, fast);
        std::printf("%-30s%10.2f%12.1f%12zu%14.1f%12.2f%14.1f%14.2f\n", name, ms, body.size() / 1024.0, body.size() / 1448 + 1,
                    usual.size() / 1024.0, usual_ms, fast.size() / 1024.0, fast_ms);
    };
    row("prometheus-cpp, text", "text/plain", &registry);
    row("prometheus-cpp's, our binary", kBinary, &registry);
    row("ours, native", kBinary, &native);
    row("ours, native + 11 ordinary", kBinary, &both);
    row("ours, text (11 ordinary)", "text/plain", &both);
}
