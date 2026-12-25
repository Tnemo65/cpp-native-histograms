// The parts of the design that only show up with several copies of the counters.
#include <atomic>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>

#include "native_histogram.h"

static int failures = 0;
static void ok(const char* name, bool passed) {
    std::printf("%s  %s\n", passed ? "PASS" : "FAIL", name);
    failures += !passed;
}
static std::uint64_t total(const nh::Buckets& b) {
    std::uint64_t t = 0;
    for (const auto& [i, n] : b) t += n;
    return t;
}
template <class F> void run(int threads, F f) {
    std::vector<std::thread> all;
    for (int t = 0; t < threads; ++t) all.emplace_back([&f, t] { f(t); });
    for (auto& t : all) t.join();
}

int main() {
    {
        nh::Histogram h;
        for (int i = 0; i < 1000000; ++i) h.Observe(i * 1e-6);
        ok("one thread never makes extra copies", h.Copies() == 1);
    }
    {
        // Many threads, very different values, few buckets: the copies end up at different resolutions.
        // Adding them up must give exactly what one thread gives when it records the same values.
        constexpr int kThreads = 8, kEach = 200000;
        const auto value = [](int t, int i) { return std::ldexp(1 + (i % 97) / 97.0, (i % (t + 1)) - t) * (i % 5 ? 1 : -1); };
        const nh::Options options{8, 0.01, 40};
        const std::vector<double> limits = {-1, 0.01, 0.5, 1, 2};
        nh::Histogram h(options, limits);
        std::atomic<bool> done{false};
        bool adds_up = true, never_falls = true;
        std::thread reader([&] {
            nh::Snapshot last = h.Collect();
            while (!done) {
                const nh::Snapshot s = h.Collect();
                adds_up = adds_up && s.count == s.zero_count + total(s.positive) + total(s.negative);
                never_falls = never_falls && s.count >= last.count && s.zero_count >= last.zero_count && s.schema <= last.schema;
                for (std::size_t i = 0; i < limits.size(); ++i) never_falls = never_falls && s.classic_counts[i] >= last.classic_counts[i];
                // Each old bucket lies inside one new bucket, so the new one can't hold less than the old ones in it.
                nh::Buckets expected;
                for (const auto& [i, n] : last.positive) expected[(i + (1 << (last.schema - s.schema)) - 1) >> (last.schema - s.schema)] += n;
                for (const auto& [i, n] : expected) { const auto f = s.positive.find(i); never_falls = never_falls && f != s.positive.end() && f->second >= n; }
                last = s;
            }
        });
        run(kThreads, [&](int t) { for (int i = 0; i < kEach; ++i) h.Observe(value(t, i)); });
        done = true;
        reader.join();
        const nh::Snapshot s = h.Collect();
        ok("a crowded histogram gets extra copies", h.Copies() > 1);
        ok("every snapshot adds up", adds_up);
        ok("no count ever falls between snapshots", never_falls);
        ok("nothing lost", s.count == std::uint64_t{kThreads} * kEach);
        ok("the bucket limit holds", s.positive.size() + s.negative.size() <= options.max_buckets);

        nh::Histogram one({s.schema, options.zero_threshold, 0}, limits);
        for (int t = 0; t < kThreads; ++t) for (int i = 0; i < kEach; ++i) one.Observe(value(t, i));
        const nh::Snapshot e = one.Collect();
        ok("same buckets as one thread", s.positive == e.positive && s.negative == e.negative && s.zero_count == e.zero_count);
        ok("same ordinary buckets as one thread", s.classic_counts == e.classic_counts);
        ok("same sum as one thread", std::fabs(s.sum - e.sum) <= 1e-9 * std::fabs(e.sum));
    }
    {
        // Load spread evenly over many histograms: none is crowded, so none should use more memory.
        std::vector<std::unique_ptr<nh::Histogram>> all;
        for (int i = 0; i < 1000; ++i) all.push_back(std::make_unique<nh::Histogram>());
        run(20, [&](int t) {
            std::uint64_t r = std::mt19937_64(static_cast<std::uint64_t>(t) + 1)();
            for (int i = 0; i < 1000000; ++i) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; all[r % 1000]->Observe(static_cast<double>(r % 1000) * 1e-4); }
        });
        std::size_t extra = 0;
        for (const auto& h : all) extra += h->Copies() > 1;
        std::printf("      %zu of 1000 evenly used histograms made extra copies\n", extra);
        ok("evenly spread load makes no extra copies", extra == 0);
    }
    {
        // Values too far apart for one array of counters.
        nh::Histogram h({8, 0, 0});
        const double values[] = {1, 1e300, 1e-300, 1, std::numeric_limits<double>::infinity(), 5e-324, 1e300, 1.001, 3, 1e-300};
        for (double v : values) { h.Observe(v); h.Observe(-v); }
        const nh::Snapshot s = h.Collect();
        nh::Buckets expected;
        for (double v : values) ++expected[nh::bucket_index(v, 8)];
        ok("values very far apart", s.positive == expected && s.negative == expected && s.count == 20);
    }
    return failures != 0;
}
