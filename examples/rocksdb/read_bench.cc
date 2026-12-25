// A service that times every read from RocksDB. How much speed does each histogram cost it?
// All data fits in RocksDB's cache, so reads are quick and the cost of measuring them shows.
#include <prometheus/histogram.h>
#include <rocksdb/cache.h>
#include <rocksdb/db.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/table.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <thread>

#include "native_histogram.h"
#include "v0.1/native_histogram.h"

using Clock = std::chrono::steady_clock;
constexpr std::uint32_t kKeys = 500000;

static rocksdb::Slice key_of(std::uint32_t n, char (&buffer)[17]) {
    std::snprintf(buffer, sizeof buffer, "%016u", n);
    return {buffer, 16};
}
static void check(const rocksdb::Status& s) {
    if (!s.ok()) { std::fprintf(stderr, "%s\n", s.ToString().c_str()); std::exit(1); }
}

struct NoTiming { static constexpr bool kTimed = false; void Observe(double) {} };
struct ClockOnly { static constexpr bool kTimed = true; void Observe(double v) { if (v < 0) std::abort(); } };
template <class H> struct Timed { static constexpr bool kTimed = true; H h; void Observe(double v) { h.Observe(v); } };

// Million reads per second, all threads together.
template <class R> double run(rocksdb::DB* db, R& recorder, int threads) {
    std::atomic<bool> counting{false}, stop{false};
    std::atomic<long long> total{0};
    std::vector<std::thread> all;
    for (int t = 0; t < threads; ++t)
        all.emplace_back([&, t] {
            std::mt19937 rng(static_cast<unsigned>(t) + 1);
            char buffer[17];
            rocksdb::PinnableSlice value;
            const rocksdb::ReadOptions options;
            long long n = 0;
            bool counted = false;
            while (!stop.load(std::memory_order_relaxed)) {
                if (!counted && counting.load(std::memory_order_relaxed)) { counted = true; n = 0; }
                const rocksdb::Slice key = key_of(rng() % kKeys, buffer);
                value.Reset();
                if constexpr (R::kTimed) {
                    const auto start = Clock::now();
                    check(db->Get(options, db->DefaultColumnFamily(), key, &value));
                    recorder.Observe(std::chrono::duration<double>(Clock::now() - start).count());
                } else {
                    check(db->Get(options, db->DefaultColumnFamily(), key, &value));
                }
                ++n;
            }
            total += n;
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto start = Clock::now();
    counting = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    stop = true;
    const double us = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    for (auto& t : all) t.join();
    return static_cast<double>(total) / us;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::puts("usage: read_bench <new folder for the database> [blocks]"); return 1; }
    const int blocks = argc > 2 ? std::atoi(argv[2]) : 20;
    rocksdb::BlockBasedTableOptions table;
    table.block_cache = rocksdb::HyperClockCacheOptions(512 << 20, 4096).MakeSharedCache();  // RocksDB's cache for many threads
    table.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10));
    rocksdb::Options options;
    options.create_if_missing = true;
    options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table));
    rocksdb::DB* raw = nullptr;
    check(rocksdb::DB::Open(options, argv[1], &raw));
    const std::unique_ptr<rocksdb::DB> db(raw);
    char buffer[17];
    for (std::uint32_t i = 0; i < kKeys; ++i) check(db->Put({}, key_of(i, buffer), std::string(100, static_cast<char>('a' + i % 26))));
    check(db->CompactRange({}, nullptr, nullptr));
    std::string value;
    for (std::uint32_t i = 0; i < kKeys; ++i) check(db->Get({}, key_of(i, buffer), &value));  // fill the cache

    std::vector<double> limits;  // 11 ordinary buckets that suit these reads: 0.25 us to 256 us
    for (int i = 0; i < 11; ++i) limits.push_back(0.25e-6 * (1 << i));
    const auto prometheus_cpp = [&](int threads) { Timed<prometheus::Histogram> r{prometheus::Histogram(limits)}; return run(db.get(), r, threads); };
    const std::vector<std::pair<const char*, std::function<double(int)>>> versions = {
        {"no timing", [&](int threads) { NoTiming r; return run(db.get(), r, threads); }},
        {"clock only", [&](int threads) { ClockOnly r; return run(db.get(), r, threads); }},
        {"prometheus-cpp", prometheus_cpp},
        {"prometheus-cpp again", prometheus_cpp},
        {"ours 0.1", [&](int threads) { Timed<nh01::Histogram> r; return run(db.get(), r, threads); }},
        {"ours 0.2", [&](int threads) { Timed<nh::Histogram> r; return run(db.get(), r, threads); }},
        {"ours 0.2 + 11 ordinary", [&](int threads) { Timed<nh::Histogram> r{nh::Histogram(nh::Options{}, limits)}; return run(db.get(), r, threads); }},
    };
    std::printf("load,threads,block,version,ns_per_value\n");
    std::mt19937 rng(std::random_device{}());
    for (int threads : {1, 8, 20})
        for (int b = 0; b < blocks; ++b) {
            auto order = versions;
            std::shuffle(order.begin(), order.end(), rng);
            for (const auto& [version, f] : order) std::printf("RocksDB reads,%d,%d,%s,%.3f\n", threads, b, version, 1000 / f(threads));
            std::fflush(stdout);
        }
}
