// The slowest recordings: 8 threads share one histogram, with and without constant scraping. Each recording is timed.
#include <prometheus/histogram.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>

#include "native_histogram.h"
#include "v0.1/native_histogram.h"

// Records nothing, so whatever it reports comes from the clock and from the system pausing threads.
struct Nothing {
    void Observe(double v) { asm volatile("" :: "m"(v)); }
    void Collect() {}
};

template <class H> void measure(const char* name, H& h, bool scraping) {
    using Clock = std::chrono::steady_clock;
    constexpr int kThreads = 8, kEach = 1500000;
    std::vector<std::vector<std::uint32_t>> all(kThreads);
    std::atomic<bool> done{false};
    std::thread scraper([&] { while (scraping && !done) { h.Collect(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } });
    rusage before, after;
    getrusage(RUSAGE_SELF, &before);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            std::mt19937_64 rng(static_cast<unsigned>(t));
            std::lognormal_distribution<double> seconds(std::log(0.001), 0.4);
            std::vector<double> values(4096);
            for (double& v : values) v = seconds(rng);
            auto& mine = all[static_cast<std::size_t>(t)];
            mine.resize(kEach);
            for (int i = 0; i < kEach; ++i) {
                const auto start = Clock::now();
                h.Observe(values[static_cast<std::size_t>(i) % 4096]);
                mine[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>((Clock::now() - start).count());
            }
        });
    for (auto& t : threads) t.join();
    getrusage(RUSAGE_SELF, &after);
    done = true;
    scraper.join();
    std::vector<std::uint32_t> ns;
    for (const auto& m : all) ns.insert(ns.end(), m.begin(), m.end());
    std::sort(ns.begin(), ns.end());
    const auto at = [&](double q) { return ns[static_cast<std::size_t>(q * static_cast<double>(ns.size() - 1))]; };
    std::printf("%-16s%-10s%8u%8u%10u%10u%12u%12ld\n", name, scraping ? "yes" : "no", at(.5), at(.99), at(.999), at(.9999), ns.back(),
                after.ru_nvcsw - before.ru_nvcsw);
}

int main() {
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};
    std::printf("%-16s%-10s%8s%8s%10s%10s%12s%12s\n", "ns per value", "scraping", "p50", "p99", "p99.9", "p99.99", "slowest", "sleeps");
    for (int round = 0; round < 2; ++round)
        for (bool scraping : {false, true}) {
            { prometheus::Histogram h(eleven); measure("prometheus-cpp", h, scraping); }
            { nh01::Histogram h; measure("ours 0.1", h, scraping); }
            { nh::Histogram h; measure("ours 0.2", h, scraping); }
            { Nothing h; measure("no recording", h, scraping); }
        }
}
