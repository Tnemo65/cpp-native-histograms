// How long does recording one value take? Every block runs every version once, in random order.
// prometheus-cpp runs twice per block, as two entries. The gap between those two is the noise.
#include <prometheus/histogram.h>

#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <thread>

#include "native_histogram.h"
#include "v0.1/native_histogram.h"
#if __has_include("eager/native_histogram.h")  // the library with one choice changed: see run.sh
#include "before/native_histogram.h"
#include "by_call/native_histogram.h"
#include "by_thread/native_histogram.h"
#include "eager/native_histogram.h"
#ifdef __aarch64__
#include "arm_call/native_histogram.h"
#pragma GCC push_options
#pragma GCC target("+lse")
#include "lse/native_histogram.h"
#pragma GCC pop_options
#endif
#define HAVE_VARIANTS
#endif

#ifdef HAVE_OTEL  // with its own default settings: 160 buckets, the finest resolution that fits, and it also keeps the lowest and highest value
#include <opentelemetry/sdk/metrics/aggregation/base2_exponential_histogram_aggregation.h>
struct OpenTelemetry {
    opentelemetry::sdk::metrics::Base2ExponentialHistogramAggregation histogram;
    void Observe(double v) { histogram.Aggregate(v); }
};
#endif

struct Nothing { void Observe(double v) { asm volatile("" :: "m"(v)); } };  // what the test itself costs

constexpr int kHistograms = 1000, kPicks = 1 << 14;
struct Pick { std::uint32_t histogram; double value; };

enum Load { kOneBusy, kFivePercentBusy, kEven };

// The same picks for every version, made before the clock starts.
static std::vector<std::vector<Pick>> picks(int threads, Load load) {
    std::vector<std::vector<Pick>> all;
    for (int t = 0; t < threads; ++t) {
        std::mt19937_64 rng(static_cast<std::uint64_t>(t) + 1);
        std::lognormal_distribution<double> seconds(std::log(0.001), 0.4);  // a 1 ms service
        auto& mine = all.emplace_back(kPicks);
        for (Pick& p : mine) {
            const bool busy = load == kFivePercentBusy && rng() % 10;
            p = {static_cast<std::uint32_t>(load == kOneBusy ? 0 : busy ? rng() % 50 : rng() % kHistograms), seconds(rng)};
        }
    }
    return all;
}

template <class H> auto has_copies(const H& h, int) -> decltype(h.Copies() > 1) { return h.Copies() > 1; }
template <class H> bool has_copies(const H&, long) { return false; }

struct Result { double ns; int crowded; };  // crowded: how many histograms made extra copies

// Nanoseconds of wall time per value recorded by all threads together.
template <class H> Result run(const std::function<std::unique_ptr<H>()>& make, const std::vector<std::vector<Pick>>& all) {
    std::vector<std::unique_ptr<H>> histograms;
    for (int i = 0; i < kHistograms; ++i) histograms.push_back(make());
    std::atomic<int> ready{0};
    std::atomic<bool> go{false}, counting{false}, stop{false};
    std::vector<long long> done(all.size() * 16);
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < all.size(); ++t)
        threads.emplace_back([&, t] {
            ++ready;
            while (!go) std::this_thread::yield();
            long long n = 0;
            bool counted = false;
            while (!stop.load(std::memory_order_relaxed)) {
                if (!counted && counting.load(std::memory_order_relaxed)) { counted = true; n = 0; }  // the warm-up doesn't count
                for (int k = 0; k < 256; ++k) {
                    const Pick& p = all[t][static_cast<std::size_t>(n + k) % kPicks];
                    histograms[p.histogram]->Observe(p.value);
                }
                n += 256;
            }
            done[t * 16] = n;
        });
    while (ready < static_cast<int>(all.size())) std::this_thread::yield();
    using Clock = std::chrono::steady_clock;
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto start = Clock::now();
    counting = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(70));
    stop = true;
    const double ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
    for (auto& t : threads) t.join();
    long long total = 0;
    for (long long n : done) total += n;
    int crowded = 0;
    for (const auto& h : histograms) crowded += has_copies(*h, 0);
    return {ns / static_cast<double>(total), crowded};
}

int main(int argc, char** argv) {
    const int blocks = argc > 1 ? std::atoi(argv[1]) : 20;
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};  // Prometheus's usual limits
    const std::vector<std::pair<const char*, std::function<Result(const std::vector<std::vector<Pick>>&)>>> versions = {
        {"prometheus-cpp", [&](const auto& p) { return run<prometheus::Histogram>([&] { return std::make_unique<prometheus::Histogram>(eleven); }, p); }},
        {"prometheus-cpp again", [&](const auto& p) { return run<prometheus::Histogram>([&] { return std::make_unique<prometheus::Histogram>(eleven); }, p); }},
#ifdef HAVE_OTEL
        {"OpenTelemetry", [&](const auto& p) { return run<OpenTelemetry>([&] { return std::make_unique<OpenTelemetry>(); }, p); }},
#endif
        {"no recording", [&](const auto& p) { return run<Nothing>([&] { return std::make_unique<Nothing>(); }, p); }},
        {"ours 0.1", [&](const auto& p) { return run<nh01::Histogram>([&] { return std::make_unique<nh01::Histogram>(); }, p); }},
        {"ours 0.2", [&](const auto& p) { return run<nh::Histogram>([&] { return std::make_unique<nh::Histogram>(); }, p); }},
        {"ours 0.2 + 11 ordinary", [&](const auto& p) { return run<nh::Histogram>([&] { return std::make_unique<nh::Histogram>(nh::Options{}, eleven); }, p); }},
#ifdef HAVE_VARIANTS
        {"variant: two looks", [&](const auto& p) { return run<nh_before::Histogram>([&] { return std::make_unique<nh_before::Histogram>(); }, p); }},
        {"variant: two looks + 11", [&](const auto& p) { return run<nh_before::Histogram>([&] { return std::make_unique<nh_before::Histogram>(nh_before::Options{}, eleven); }, p); }},
        {"variant: copy by thread", [&](const auto& p) { return run<nh_by_thread::Histogram>([&] { return std::make_unique<nh_by_thread::Histogram>(); }, p); }},
        {"variant: processor by call", [&](const auto& p) { return run<nh_by_call::Histogram>([&] { return std::make_unique<nh_by_call::Histogram>(); }, p); }},
        {"variant: copies sooner", [&](const auto& p) { return run<nh_eager::Histogram>([&] { return std::make_unique<nh_eager::Histogram>(); }, p); }},
#ifdef __aarch64__
        {"variant: no ARM swap", [&](const auto& p) { return run<nh_arm_call::Histogram>([&] { return std::make_unique<nh_arm_call::Histogram>(); }, p); }},
        {"variant: ARMv8.1", [&](const auto& p) { return run<nh_lse::Histogram>([&] { return std::make_unique<nh_lse::Histogram>(); }, p); }},
        {"variant: ARMv8.1 + 11", [&](const auto& p) { return run<nh_lse::Histogram>([&] { return std::make_unique<nh_lse::Histogram>(nh_lse::Options{}, eleven); }, p); }},
#endif
#endif
    };
    std::printf("load,threads,block,version,ns_per_value,crowded\n");
    std::mt19937 rng(std::random_device{}());
    for (const auto& [name, load, threads] : std::vector<std::tuple<const char*, Load, int>>{
             {"one thread", kOneBusy, 1}, {"one busy", kOneBusy, 4}, {"one busy", kOneBusy, 8}, {"one busy", kOneBusy, 20},
             {"5% busy", kFivePercentBusy, 4}, {"5% busy", kFivePercentBusy, 8}, {"5% busy", kFivePercentBusy, 20}, {"even", kEven, 8}, {"even", kEven, 20}}) {
        const auto p = picks(threads, load);
        for (int b = 0; b < blocks; ++b) {
            auto order = versions;
            std::shuffle(order.begin(), order.end(), rng);
            for (const auto& [version, f] : order) {
                const Result r = f(p);
                std::printf("%s,%d,%d,%s,%.3f,%d\n", name, threads, b, version, r.ns, r.crowded);
            }
        }
        std::fflush(stdout);
    }
}
