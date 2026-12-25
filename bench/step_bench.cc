// One thread: where do the nanoseconds of one recording go? The parts overlap, so they don't add up to the whole.
#include <cstdio>
#include <mutex>
#include <random>
#include <thread>

#include "native_histogram.h"
static void measure() {
    std::mt19937_64 rng(1);
    std::lognormal_distribution<double> d(std::log(0.001), 0.4);
    std::vector<double> v(1 << 14);
    for (auto& x : v) x = d(rng);
    std::lognormal_distribution<double> all_over(std::log(0.05), 1.5);  // values in every ordinary bucket
    std::vector<double> spread(v.size());
    for (auto& x : spread) x = all_over(rng);
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};
    long sink = 0;
    const auto t = [&](const char* name, auto f) {
        double best = 1e9;  // the least disturbed of 30 runs
        for (int run = 0; run < 30; ++run) {
            const auto start = std::chrono::steady_clock::now();
            for (int k = 0; k < 20; ++k) for (double x : v) f(x);
            const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
            best = std::min(best, ns / (20.0 * static_cast<double>(v.size())));
        }
        std::printf("%-44s%6.2f ns\n", name, best);
    };
    nh::detail::TinyLock lock;
    std::mutex m;
    nh::Histogram h, h11({}, eleven);
    std::vector<std::uint64_t> flat(4096);
    double sum = 0;
    t("nothing (loop)", [&](double x) { asm volatile("" :: "m"(x)); });
    t("find the bucket", [&](double x) { sink += nh::detail::finest_index(x); asm volatile("" :: "r"(sink)); });
    t("find 1 of 11 ordinary buckets", [&](double x) { sink += std::lower_bound(eleven.begin(), eleven.end(), x) - eleven.begin(); asm volatile("" :: "r"(sink)); });
    t("find 1 of 11 by counting", [&](double x) { for (const double limit : eleven) sink += limit < x; asm volatile("" :: "r"(sink)); });
    t("our lock and unlock", [&](double) { lock.Try(); asm volatile("" ::: "memory"); lock.Release(); });
    t("std::mutex lock and unlock", [&](double) { m.lock(); asm volatile("" ::: "memory"); m.unlock(); });
    t("bucket + plain array and sum, no lock", [&](double x) { ++flat[(nh::detail::coarser(nh::detail::finest_index(x), 5)) & 4095]; sum += x; asm volatile("" ::: "memory"); });
    t("whole Observe", [&](double x) { h.Observe(x); });
    t("whole Observe + 11 ordinary", [&](double x) { h11.Observe(x); });
    t("whole Observe, always the value 0", [&](double x) { h.Observe(0 * x); });
    v = spread;
    std::printf("With values all over the ordinary buckets:\n");
    t("find the bucket", [&](double x) { sink += nh::detail::finest_index(x); asm volatile("" :: "r"(sink)); });
    t("find 1 of 11 ordinary buckets", [&](double x) { sink += std::lower_bound(eleven.begin(), eleven.end(), x) - eleven.begin(); asm volatile("" :: "r"(sink)); });
    t("find 1 of 11 by counting", [&](double x) { for (const double limit : eleven) sink += limit < x; asm volatile("" :: "r"(sink)); });
    nh::Histogram wide, wide11({}, eleven);
    t("whole Observe", [&](double x) { wide.Observe(x); });
    t("whole Observe + 11 ordinary", [&](double x) { wide11.Observe(x); });
    asm volatile("" :: "r"(sink), "m"(sum));
}

// In a second thread, because std::mutex skips its atomic operations while a program has only one.
int main() { std::thread(measure).join(); }
