// Many threads record while another keeps taking snapshots. Every snapshot must add up, and nothing may be lost.
#include <atomic>
#include <cstdio>
#include <thread>

#include "native_histogram.h"

static std::uint64_t in_buckets(const nh::Snapshot& s) {
    std::uint64_t total = s.zero_count;
    for (const auto* b : {&s.positive, &s.negative}) for (const auto& [i, n] : *b) total += n;
    return total;
}

int main() {
    constexpr int kThreads = 8, kEach = 50000;
    nh::Histogram h({8, 0, 40});  // starts very fine with few buckets allowed, so merging happens during the run
    std::atomic<bool> done{false};
    bool good = true;
    int snapshots = 0;
    std::thread reader([&] {
        std::uint64_t last = 0;
        while (!done) {
            const nh::Snapshot s = h.Collect();
            good = good && in_buckets(s) == s.count && s.count >= last;
            last = s.count;
            ++snapshots;
        }
    });
    std::vector<std::thread> writers;
    for (int t = 0; t < kThreads; ++t)
        writers.emplace_back([&h, t] { for (int i = 1; i <= kEach; ++i) h.Observe((t % 2 ? -1 : 1) * i * 0.001); });
    for (auto& w : writers) w.join();
    done = true;
    reader.join();
    const nh::Snapshot s = h.Collect();
    good = good && s.count == std::uint64_t{kThreads} * kEach && in_buckets(s) == s.count && s.schema < 8;
    std::printf("%s: %llu of %d recorded, schema went from 8 to %d, %d snapshots checked\n", good ? "PASS" : "FAIL",
                static_cast<unsigned long long>(s.count), kThreads * kEach, s.schema, snapshots);
    return !good;
}
