// For the race detector: record, add and remove series, and scrape in both formats, all at the same time.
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
    int removed = 0;
    threads.emplace_back([&] {
        do {
            nh::Histogram& h = family.Add({{"n", "short-lived"}}, {0.1, 1});
            h.Observe(0.5);
            family.Remove(&h);
            ++removed;
        } while (!done);
    });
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
    const bool good = total == std::uint64_t{kThreads} * kEach && collected[0].metric.size() == 5 && removed > 0;
    std::printf("%s: %llu of %d recorded while scraping, %d short-lived series removed\n", good ? "PASS" : "FAIL",
                static_cast<unsigned long long>(total), kThreads * kEach, removed);

    nh::Histogram stranger, &h = family.Add({{"n", "0"}});
    family.Remove(&stranger);  // not in this family: nothing happens
    const std::size_t before = family.Collect()[0].metric.size();
    family.Remove(&h);
    const std::size_t after = family.Collect()[0].metric.size();
    const bool fresh = family.Add({{"n", "0"}}).Collect().count == 0;
    const bool removes = before == 5 && after == 4 && fresh;
    std::printf("%s: removes only the series asked for, and it starts from zero if added again\n", removes ? "PASS" : "FAIL");
    return !(good && removes);
}
