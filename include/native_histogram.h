// Prometheus native histograms for C++17.
// Each histogram starts with one copy of its counters and makes more only when threads get in each other's way.
// The rules follow the public spec: https://prometheus.io/docs/specs/native_histograms/
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nh {

using Buckets = std::map<int, std::uint64_t>;  // bucket number -> count, only for buckets in use
using Labels = std::vector<std::pair<std::string, std::string>>;

struct Options {
    int schema = 3;                                 // 2^schema buckets per doubling. 3 means each is 9% wide
    double zero_threshold = std::ldexp(1.0, -128);  // values this close to zero share one bucket
    std::size_t max_buckets = 160;                  // above this, neighbouring buckets are merged. 0 means no limit
};

struct Snapshot {
    int schema = 0;
    double zero_threshold = 0, sum = 0;
    std::uint64_t count = 0, zero_count = 0;
    Buckets positive, negative;
    std::vector<double> classic_bounds;         // ordinary buckets, if wanted: upper limits, each inclusive
    std::vector<std::uint64_t> classic_counts;  // one per limit, not added up. Larger values are only in count
};

namespace detail {
// Upper limits of the 256 finest buckets in [0.5, 1), then 1. Coarser buckets use every 2nd, 4th... of them.
inline constexpr double kBounds[257] = {
#include "nh_bounds.inc"
    1.0};

// Where to start looking in kBounds, given the top 8 bits of the fraction. The answer is at most 2 steps further.
struct Starts {
    std::uint16_t at[256] = {};
    constexpr Starts() {
        int k = 0;
        for (int i = 0; i < 256; ++i) {
            while (kBounds[k] < 0.5 + i / 512.0) ++k;
            at[i] = static_cast<std::uint16_t>(k);
        }
    }
};
inline constexpr Starts kStarts;

// Bucket number of |v| at schema 8, the finest. v must not be NaN.
inline int finest_index(double v) {
    v = std::fabs(v);
    if (v > std::numeric_limits<double>::max()) return 1024 * 256 + 1;  // infinity: the one after the last real bucket
    int exp = -1022;
    if (v < std::numeric_limits<double>::min()) {  // too small to have a full set of bits
        v *= 18014398509481984.0;                  // 2^54, exact
        exp -= 54;
    }
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    exp += static_cast<int>(bits >> 52);  // v = fraction * 2^exp, with the fraction in [0.5, 1)
    bits = (bits & 0xfffffffffffff) | std::uint64_t{1022} << 52;
    double fraction;
    std::memcpy(&fraction, &bits, 8);
    int k = kStarts.at[bits >> 44 & 0xff];
    while (kBounds[k] < fraction) ++k;  // first limit that is >= the fraction
    return k + (exp - 1) * 256;
}

// The same bucket at a coarser schema: 2^by neighbours become one, so divide and round up.
inline int coarser(int index, int by) { return (index + (1 << by) - 1) >> by; }

inline Buckets coarser(const Buckets& b, int by) {
    Buckets wider;
    for (const auto& [i, n] : b) wider[coarser(i, by)] += n;
    return wider;
}

// Counts per bucket. Nearby buckets, which is nearly always all of them, sit in one array.
class Counts {
public:
    void Add(int index, std::uint64_t n = 1) {
        const std::size_t at = static_cast<std::size_t>(static_cast<std::int64_t>(index) - first_);
        if (at < near_.size()) {
            used_ += near_[at] == 0;
            near_[at] += n;
        } else {
            AddOutside(index, n);
        }
    }
    std::size_t Used() const { return used_; }
    void AddTo(Buckets& out, int by) const {
        for (std::size_t k = 0; k < near_.size(); ++k)
            if (near_[k]) out[coarser(first_ + static_cast<int>(k), by)] += near_[k];
        for (const auto& [i, n] : far_) out[coarser(i, by)] += n;
    }
    void Coarsen() {
        Buckets wider;
        AddTo(wider, 1);
        *this = Counts();
        for (const auto& [i, n] : wider) Add(i, n);
    }

private:
    static constexpr int kStep = 32, kMostNear = 512;

    void AddOutside(int index, std::uint64_t n) {
        // Grow the array in steps of 32 to reach this bucket, unless that makes it too long.
        const int size = static_cast<int>(near_.size());
        int first = size ? first_ : index - kStep / 2, last = size ? first_ + size : first + kStep;
        while (index < first && last - first <= kMostNear) first -= kStep;
        while (index >= last && last - first <= kMostNear) last += kStep;
        if (last - first <= kMostNear) {
            std::vector<std::uint64_t> wider(static_cast<std::size_t>(last - first));
            std::copy(near_.begin(), near_.end(), wider.begin() + (size ? first_ - first : 0));
            near_.swap(wider);
            first_ = first;
            Add(index, n);
        } else {
            std::uint64_t& count = far_[index];
            used_ += count == 0;
            count += n;
        }
    }

    int first_ = 0;  // bucket number of near_[0]
    std::size_t used_ = 0;
    std::vector<std::uint64_t> near_;
    Buckets far_;  // never holds a bucket that near_ covers, because near_ can't grow far enough to reach one
};

// A lock held for a few nanoseconds. Threads that can't get it try another copy before they wait.
class TinyLock {
public:
    bool Try() { return !held_.load(std::memory_order_relaxed) && !held_.exchange(true, std::memory_order_acquire); }
    void Release() { held_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> held_{false};
};

// Between two failed rounds of trying. Sleeping matters if the holder can't run until this thread stops.
inline void wait(int round) {
    if (round < 16) std::this_thread::yield();
    else std::this_thread::sleep_for(std::chrono::microseconds(50));
}
}  // namespace detail

// Number of the bucket that holds |v|. Bucket i covers (2^((i-1)/2^schema), 2^(i/2^schema)].
// v must not be NaN.
inline int bucket_index(double v, int schema) { return detail::coarser(detail::finest_index(v), 8 - schema); }

class Histogram {
public:
    // classic_bounds adds ordinary buckets beside the native ones, so existing dashboards keep working.
    explicit Histogram(Options o = {}, std::vector<double> classic_bounds = {}) : options_(o) {
        if (o.schema < -4 || o.schema > 8) throw std::invalid_argument("schema must be from -4 to 8");
        if (!(o.zero_threshold >= 0)) throw std::invalid_argument("zero_threshold must be 0 or more");
        if (!classic_bounds.empty() && classic_bounds.back() == std::numeric_limits<double>::infinity())
            classic_bounds.pop_back();  // the count of all values already covers it
        for (std::size_t i = 0; i < classic_bounds.size(); ++i)
            if (std::isnan(classic_bounds[i]) || (i && classic_bounds[i] <= classic_bounds[i - 1]))
                throw std::invalid_argument("classic bucket limits must be increasing");
        classic_bounds_ = std::move(classic_bounds);
        first_.Start(o.schema, classic_bounds_.size());
    }
    ~Histogram() { delete[] more_.load(); }
    Histogram(const Histogram&) = delete;
    Histogram& operator=(const Histogram&) = delete;

    // Records one value. Any thread may call it at any time.
    void Observe(double v) {
        const int finest = std::isnan(v) ? 0 : detail::finest_index(v);
        const auto limit = std::lower_bound(classic_bounds_.begin(), classic_bounds_.end(), v) - classic_bounds_.begin();
        bool crowded = false;
        {
            const Held held(*this, crowded);
            Record(*held.copy, v, finest, static_cast<std::size_t>(limit));
        }
        if (crowded) MakeCopies();
    }

    // The total so far. Values recorded while it runs may be included or not, but each one counts fully or not at all.
    Snapshot Collect() const {
        Snapshot s;
        s.schema = options_.schema;
        s.zero_threshold = options_.zero_threshold;
        s.classic_bounds = classic_bounds_;
        s.classic_counts.resize(classic_bounds_.size());
        AddTo(s, first_);
        if (const Copy* more = more_.load(std::memory_order_acquire)) {
            for (unsigned i = 0; i < MostCopies(); ++i) AddTo(s, more[i]);
            while (TooMany(s.positive.size() + s.negative.size()) && s.schema > -4) {
                --s.schema;
                s.positive = detail::coarser(s.positive, 1);
                s.negative = detail::coarser(s.negative, 1);
            }
        }
        return s;
    }

    // How many copies of its counters this histogram has made. 1 unless threads crowd it.
    std::size_t Copies() const { return more_.load(std::memory_order_acquire) ? 1 + MostCopies() : 1; }

private:
    // Two cache lines each, because processors often fetch lines in pairs.
    struct alignas(128) Copy {
        mutable detail::TinyLock lock;
        int schema = 0;
        std::uint64_t count = 0, zero_count = 0;
        double sum = 0;
        detail::Counts positive, negative;
        std::vector<std::uint64_t> classic_counts;
        std::uint64_t collisions = 0, counted_from = 0;

        void Start(int start_schema, std::size_t classic_limits) {
            schema = start_schema;
            classic_counts.resize(classic_limits);
        }
    };

    // Finds a copy no other thread is using and holds its lock.
    struct Held {
        Copy* copy;
        Held(Histogram& h, bool& crowded) {
            Copy* more = h.more_.load(std::memory_order_acquire);
            unsigned& slot = Slot();
            copy = more ? &more[slot] : &h.first_;
            if (copy->lock.Try()) return;
            for (int round = 0;; ++round) {
                if (more) {
                    for (unsigned i = 1; i <= MostCopies(); ++i) {
                        const unsigned next = (slot + i) % MostCopies();
                        if (more[next].lock.Try()) {
                            slot = next;  // stay here, away from whoever was in the way
                            copy = &more[next];
                            return;
                        }
                    }
                } else if (copy->lock.Try()) {
                    // 64 collisions within 800 values: threads keep meeting here. With 20 threads and 1,000 evenly
                    // used histograms, about 2 in 100 values collide, and extra copies would only waste memory.
                    if (++copy->collisions == 64) {
                        crowded = copy->count - copy->counted_from < 800;
                        copy->collisions = 0;
                        copy->counted_from = copy->count;
                    }
                    return;
                }
                detail::wait(round);
            }
        }
        ~Held() { copy->lock.Release(); }
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
    };

    // As many as the machine runs threads at once. More would only use memory.
    static unsigned MostCopies() {
        static const unsigned n = std::min(64u, std::max(2u, std::thread::hardware_concurrency()));
        return n;
    }

    // The copy this thread tries first, in every histogram that has several.
    static unsigned& Slot() {
        static std::atomic<unsigned> next{0};
        thread_local unsigned slot = next.fetch_add(1, std::memory_order_relaxed) % MostCopies();
        return slot;
    }

    bool TooMany(std::size_t buckets) const { return options_.max_buckets && buckets > options_.max_buckets; }

    void Record(Copy& c, double v, int finest, std::size_t classic) {
        ++c.count;
        c.sum += v;
        if (std::isnan(v)) return;  // counted, but it belongs to no bucket
        if (classic < c.classic_counts.size()) ++c.classic_counts[classic];
        if (std::fabs(v) <= options_.zero_threshold) ++c.zero_count;
        else (v > 0 ? c.positive : c.negative).Add(detail::coarser(finest, 8 - c.schema));
        // At most one merge per call, like the Go client. If one wasn't enough, the next call continues,
        // even when its own value is near zero.
        if (TooMany(c.positive.Used() + c.negative.Used()) && c.schema > -4) {
            --c.schema;
            c.positive.Coarsen();
            c.negative.Coarsen();
        }
    }

    void MakeCopies() {
        std::unique_ptr<Copy[]> more(new Copy[MostCopies()]);
        for (unsigned i = 0; i < MostCopies(); ++i) more[i].Start(options_.schema, classic_bounds_.size());
        Copy* none = nullptr;
        if (more_.compare_exchange_strong(none, more.get(), std::memory_order_acq_rel)) more.release();
    }

    static void AddTo(Snapshot& s, const Copy& c) {
        for (int round = 0; !c.lock.Try(); ++round) detail::wait(round);
        struct Release { const Copy& c; ~Release() { c.lock.Release(); } } release{c};
        if (c.schema < s.schema) {
            s.positive = detail::coarser(s.positive, s.schema - c.schema);
            s.negative = detail::coarser(s.negative, s.schema - c.schema);
            s.schema = c.schema;
        }
        s.count += c.count;
        s.sum += c.sum;
        s.zero_count += c.zero_count;
        for (std::size_t i = 0; i < s.classic_counts.size(); ++i) s.classic_counts[i] += c.classic_counts[i];
        c.positive.AddTo(s.positive, c.schema - s.schema);
        c.negative.AddTo(s.negative, c.schema - s.schema);
    }

    const Options options_;
    std::vector<double> classic_bounds_;  // never changes after the constructor
    std::atomic<Copy*> more_{nullptr};    // once made, copies stay until the histogram is destroyed
    Copy first_;
};

// ---- Prometheus protobuf format, written by hand so no protobuf library is needed ----
// Field numbers come from io/prometheus/client/metrics.proto.

constexpr const char* kContentType =
    "application/vnd.google.protobuf; proto=io.prometheus.client.MetricFamily; encoding=delimited";

namespace detail {
inline void varint(std::string& o, std::uint64_t v) {
    for (; v >= 0x80; v >>= 7) o += static_cast<char>(v | 0x80);
    o += static_cast<char>(v);
}
inline std::uint64_t zigzag(std::int64_t v) {  // small negative numbers stay short
    return (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
}
inline void number(std::string& o, int field, std::uint64_t v) { varint(o, field << 3); varint(o, v); }
inline void real(std::string& o, int field, double v) {
    varint(o, field << 3 | 1);
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    for (int i = 0; i < 8; ++i) o += static_cast<char>(bits >> (8 * i));
}
inline void bytes(std::string& o, int field, const std::string& v) {
    varint(o, field << 3 | 2);
    varint(o, v.size());
    o += v;
}
// Buckets are sent as runs ("spans") plus the change in count from one bucket to the next.
inline void buckets(std::string& o, int span_field, int delta_field, const Buckets& b) {
    std::string deltas;
    std::int64_t previous = 0;
    int next = 0, offset = 0;
    std::uint32_t length = 0;
    const auto add = [&](std::int64_t n) { number(deltas, delta_field, zigzag(n - previous)); previous = n; ++length; };
    const auto close = [&] {
        std::string span;
        number(span, 1, zigzag(offset));
        number(span, 2, length);
        bytes(o, span_field, span);
    };
    for (const auto& [i, n] : b) {
        const int gap = i - next;
        if (length == 0 || gap > 2) {  // start a new run
            if (length) close();
            offset = gap;
            length = 0;
        } else {
            for (int k = 0; k < gap; ++k) add(0);  // a gap of 1 or 2 is cheaper to fill than to skip
        }
        add(static_cast<std::int64_t>(n));
        next = i + 1;
    }
    if (length) close();
    o += deltas;
}
}  // namespace detail

namespace detail {
inline std::string family_header(const std::string& name, const std::string& help, int type) {
    std::string family;
    bytes(family, 1, name);
    bytes(family, 2, help);
    number(family, 3, type);
    return family;
}
inline void label(std::string& metric, const std::string& name, const std::string& value) {
    std::string pair;
    bytes(pair, 1, name);
    bytes(pair, 2, value);
    bytes(metric, 1, pair);
}
inline void classic_bucket(std::string& histogram, std::uint64_t cumulative_count, double upper_bound) {
    std::string bucket;
    number(bucket, 1, cumulative_count);
    real(bucket, 2, upper_bound);
    bytes(histogram, 3, bucket);
}
inline void finish_family(std::string& out, const std::string& family) {
    varint(out, family.size());
    out += family;
}
}  // namespace detail

// One metric family: every series that shares a name. Append it to the body of a scrape response.
// name, help and labels must be valid UTF-8, and each series needs a different set of labels.
inline void append_family(std::string& out, const std::string& name, const std::string& help,
                          const std::vector<std::pair<Labels, Snapshot>>& series) {
    using namespace detail;
    std::string family = family_header(name, help, 4);  // 4: HISTOGRAM
    for (const auto& [labels, s] : series) {
        std::string h, metric;
        number(h, 1, s.count);
        real(h, 2, s.sum);
        std::uint64_t cumulative = 0;
        for (std::size_t i = 0; i < s.classic_bounds.size(); ++i)
            classic_bucket(h, cumulative += s.classic_counts[i], s.classic_bounds[i]);
        number(h, 5, zigzag(s.schema));
        real(h, 6, s.zero_threshold);
        number(h, 7, s.zero_count);
        buckets(h, 9, 10, s.negative);
        buckets(h, 12, 13, s.positive);
        // Without this empty run, Prometheus would take an empty histogram for a classic one.
        if (s.zero_threshold == 0 && s.zero_count == 0 && s.positive.empty() && s.negative.empty())
            bytes(h, 12, std::string("\x08\x00\x10\x00", 4));
        for (const auto& [k, v] : labels) label(metric, k, v);
        bytes(metric, 7, h);
        bytes(family, 4, metric);
    }
    finish_family(out, family);
}

}  // namespace nh
