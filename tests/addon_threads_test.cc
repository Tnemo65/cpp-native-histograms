// For the race detector: record, add new series and scrape in both formats, all at the same time.
#include <prometheus/registry.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "nh_prometheus_cpp.h"

int main() {
    constexpr int kThreads = 4, kEach = 20000;
    prometheus::Registry registry;
    nh::HistogramFamily family("t_seconds", "Test.", {8, 0, 40});
    std::atomic<bool> done{false};
    std::vector<std::thread> threads;
    for (const char* accept : {"application/vnd.google.protobuf;encoding=delimited", "text/plain"})
        threads.emplace_back([&, accept] { while (!done) nh::Scrape(accept, {&registry, &family}); });
    std::vector<std::thread> writers;
    for (int t = 0; t < kThreads; ++t)
        writers.emplace_back([&] {
            for (int i = 0; i < kEach; ++i) family.Add({{"n", std::to_string(i % 5)}}, {0.1, 1}).Observe(i * 0.001);
        });
    for (auto& w : writers) w.join();
    done = true;
    for (auto& t : threads) t.join();
    std::uint64_t total = 0;
    const auto collected = family.Collect();
    for (const auto& m : collected[0].metric) total += m.histogram.sample_count;
    const bool good = total == std::uint64_t{kThreads} * kEach;
    std::printf("%s: %llu of %d recorded while scraping\n", good ? "PASS" : "FAIL", static_cast<unsigned long long>(total), kThreads * kEach);
    return !good;
}
