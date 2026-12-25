// What the extra speed costs: memory per histogram, and how long a scrape takes to read one.
#include <prometheus/histogram.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <random>
#include <thread>

#include "native_histogram.h"
#include "v0.1/native_histogram.h"

static std::atomic<std::size_t> allocated{0};
static void* take(std::size_t n, std::size_t align) {
    // The size sits just before the block, so delete can subtract it.
    const std::size_t head = std::max<std::size_t>(align, 16);
    char* p = static_cast<char*>(std::aligned_alloc(head, (n + 2 * head - 1) / head * head));
    if (!p) throw std::bad_alloc();
    *reinterpret_cast<std::size_t*>(p) = n;
    allocated += n;
    return p + head;
}
static void give(void* p, std::size_t align) {
    if (!p) return;
    char* start = static_cast<char*>(p) - std::max<std::size_t>(align, 16);
    allocated -= *reinterpret_cast<std::size_t*>(start);
    std::free(start);
}
void* operator new(std::size_t n) { return take(n, 16); }
void* operator new(std::size_t n, std::align_val_t a) { return take(n, static_cast<std::size_t>(a)); }
void* operator new[](std::size_t n) { return take(n, 16); }
void* operator new[](std::size_t n, std::align_val_t a) { return take(n, static_cast<std::size_t>(a)); }
void operator delete(void* p) noexcept { give(p, 16); }
void operator delete(void* p, std::size_t) noexcept { give(p, 16); }
void operator delete(void* p, std::align_val_t a) noexcept { give(p, static_cast<std::size_t>(a)); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { give(p, static_cast<std::size_t>(a)); }
void operator delete[](void* p) noexcept { give(p, 16); }
void operator delete[](void* p, std::size_t) noexcept { give(p, 16); }
void operator delete[](void* p, std::align_val_t a) noexcept { give(p, static_cast<std::size_t>(a)); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { give(p, static_cast<std::size_t>(a)); }

template <class H> void measure(const char* name, const std::function<std::unique_ptr<H>()>& make) {
    const auto record = [](H& h, unsigned seed, int n) {
        std::mt19937_64 rng(seed);
        std::lognormal_distribution<double> seconds(std::log(0.001), 0.4);
        for (int i = 0; i < n; ++i) h.Observe(seconds(rng));
    };
    const std::size_t before = allocated;
    const auto h = make();
    const std::size_t idle = allocated - before;
    record(*h, 1, 100000);
    const std::size_t used = allocated - before;
    const auto collect_us = [&] {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 2000; ++i) { const auto s = h->Collect(); static volatile const void* sink; sink = &s; (void)sink; }
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 2000;
    };
    const double calm_us = collect_us();
    std::vector<std::thread> threads;
    threads.reserve(20);
    for (unsigned t = 0; t < 20; ++t) threads.emplace_back([&, t] { record(*h, t, 300000); });
    for (auto& t : threads) t.join();
    std::vector<std::thread>().swap(threads);
    const std::size_t crowded = allocated - before;
    std::printf("%-24s%8zu%12zu%18zu%14.1f%18.1f\n", name, idle, used, crowded, calm_us, collect_us());
}

int main() {
    const std::vector<double> eleven = {.005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5, 10};
    std::printf("%-24s%8s%12s%18s%14s%18s\n", "bytes per histogram", "unused", "used", "used by 20 thr.", "read, us", "after 20 thr., us");
    measure<prometheus::Histogram>("prometheus-cpp", [&] { return std::make_unique<prometheus::Histogram>(eleven); });
    measure<nh01::Histogram>("ours 0.1", [] { return std::make_unique<nh01::Histogram>(); });
    measure<nh::Histogram>("ours 0.2", [] { return std::make_unique<nh::Histogram>(); });
}
