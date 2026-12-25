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

#ifdef __linux__
#include <sched.h>
#if __GNUC__ >= 11 && __has_include(<sys/rseq.h>)  // glibc 2.35 or newer
#include <sys/rseq.h>
#define NH_READ_CPU
#endif
#endif

// ARM processors have had a one-instruction atomic swap since about 2017 (ARMv8.1). Unless told to require it, GCC calls a
// helper function instead. The race detector can't see inside assembly, so it gets the normal version.
#if defined(__aarch64__) && defined(__linux__) && defined(__GNUC__) && !defined(__ARM_FEATURE_ATOMICS) && !defined(__SANITIZE_THREAD__)
#include <sys/auxv.h>
#define NH_ARM_SWAP
#endif

// Keep the functions that record a value short and fast: NH_RARE and NH_APART stay out of them, NH_INLINE goes in.
#if defined(__GNUC__)
#define NH_RARE __attribute__((noinline, cold))
#define NH_APART __attribute__((noinline))
#define NH_INLINE __attribute__((always_inline)) inline
#else
#define NH_RARE
#define NH_APART
#define NH_INLINE inline
#endif

namespace nh {

using Buckets = std::vector<std::pair<int, std::uint64_t>>;  // bucket number and count, in order, only for buckets in use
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
// Upper limits of the 256 finest buckets in [0.5, 1). Coarser buckets use every 2nd, 4th... of them.
inline constexpr double kBounds[256] = {
#include "nh_bounds.inc"
};

inline constexpr std::uint64_t kInCell = 0x7ffffffffff;  // the 43 fraction bits that say where in its cell a number is

// The numbers from 0.5 to 1, cut into 512 equal cells. No cell has more than one limit inside it.
// An entry holds the number of the first limit that isn't below the cell, shifted up by 43 bits. Under it is a number chosen
// so that adding a value's place in the cell carries 1 into the upper part exactly when the value is past the limit.
// So finding a bucket is one read and one addition, with nothing to guess. Kendall Willets counts decimal digits this way.
struct Table {
    std::uint64_t cell[512] = {};
    bool one_look_is_enough = true;
    constexpr Table() {
        std::uint64_t limit[257] = {};
        for (int k = 0; k < 256; ++k) limit[k] = static_cast<std::uint64_t>((kBounds[k] * 2 - 1) * 4503599627370496.0);  // 2^52, exact
        limit[256] = std::uint64_t{1} << 52;  // stands for 1, which is past the last cell
        std::uint64_t k = 0;
        for (std::uint64_t i = 0; i < 512; ++i) {
            while (limit[k] >> 43 < i) ++k;
            cell[i] = k << 43;
            if (limit[k] >> 43 != i) continue;  // no limit in this cell, so nothing may carry
            cell[i] += kInCell - (limit[k] & kInCell);
            if (limit[k + 1] >> 43 == i) one_look_is_enough = false;
        }
    }
};
inline constexpr Table kTable;
static_assert(kTable.one_look_is_enough, "finest_index looks at one limit only");

// Bucket number of |v| at schema 8, the finest. v must not be NaN.
inline int finest_index(double v) {
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    bits &= ~(std::uint64_t{1} << 63);  // drop the sign
    int exp = static_cast<int>(bits >> 52) - 1022;  // |v| = fraction * 2^exp, with the fraction in [0.5, 1)
    if (exp == 1025) return 1024 * 256 + 1;         // infinity: the one after the last real bucket
    if (exp == -1022) {                             // too small to have a full set of bits
        v = std::fabs(v) * 18014398509481984.0;     // 2^54, exact
        std::memcpy(&bits, &v, 8);
        exp = static_cast<int>(bits >> 52) - 1022 - 54;
    }
    // First limit that is >= the fraction. No branches, because a processor can't guess them for random values.
    return static_cast<int>((kTable.cell[bits >> 43 & 511] + (bits & kInCell)) >> 43) + (exp - 1) * 256;
}

// The same bucket at a coarser schema: 2^by neighbours become one, so divide and round up.
inline int coarser(int index, int by) { return (index + (1 << by) - 1) >> by; }

// The first ordinary bucket whose limit is v or more. With few limits, count the ones below v. That takes no branches, and a
// processor often guesses those of a search wrong when values are spread out.
inline std::size_t ordinary_bucket(const std::vector<double>& limits, double v) {
    const std::size_t n = limits.size();
    if (n > 32) return static_cast<std::size_t>(std::lower_bound(limits.begin(), limits.end(), v) - limits.begin());
    std::size_t below = 0, i = 0;
#if defined(__GNUC__)  // Two at a time. GCC and Clang turn this into the right instructions on both x86 and ARM.
    typedef double Two __attribute__((vector_size(16)));
    typedef long long TwoCounts __attribute__((vector_size(16)));
    TwoCounts counts{};
    for (; i + 2 <= n; i += 2) {
        Two two;
        std::memcpy(&two, &limits[i], 16);
        counts -= (TwoCounts)(two < Two{v, v});  // true is -1
    }
    below = static_cast<std::size_t>(counts[0] + counts[1]);
#endif
    for (; i < n; ++i) below += limits[i] < v;
    return below;
}

// Counts per bucket. Nearby buckets, which is nearly always all of them, sit in one array.
class Counts {
public:
    // Returns true if the bucket was empty before.
    bool Add(int index, std::uint64_t n = 1) {
        const std::size_t at = static_cast<std::size_t>(static_cast<std::int64_t>(index) - first_);
        if (at >= size_) return AddOutside(index, n);
        std::uint64_t& count = near_[at / 8].count[at % 8];
        const bool was_empty = count == 0;
        count += n;
        return was_empty;
    }
    // The count of a bucket that's in use, or null. Also null for the few buckets outside the array.
    std::uint64_t* InUse(int index) {
        const std::size_t at = static_cast<std::size_t>(static_cast<std::int64_t>(index) - first_);
        if (at >= size_) return nullptr;
        std::uint64_t& count = near_[at / 8].count[at % 8];
        return count ? &count : nullptr;
    }
    template <class F> void ForEach(F f) const {  // in order, buckets in use only
        auto far = far_ ? far_->begin() : std::map<int, std::uint64_t>::const_iterator();
        if (far_) for (; far != far_->end() && far->first < first_; ++far) f(far->first, far->second);
        for (std::size_t at = 0; at < size_; ++at)
            if (const std::uint64_t n = near_[at / 8].count[at % 8]) f(first_ + static_cast<int>(at), n);
        if (far_) for (; far != far_->end(); ++far) f(far->first, far->second);
    }
    void AddTo(Counts& out, int by) const {
        ForEach([&](int i, std::uint64_t n) { out.Add(coarser(i, by), n); });
    }
    void Coarsen(int by) {
        Counts wider;
        AddTo(wider, by);
        *this = std::move(wider);
    }
    void CopyFrom(const Counts& other) {
        first_ = other.first_;
        size_ = other.size_;
        near_.reset(size_ ? new Line[size_ / 8] : nullptr);
        std::copy_n(other.near_.get(), size_ / 8, near_.get());
        far_.reset(other.far_ ? new std::map<int, std::uint64_t>(*other.far_) : nullptr);
    }
    Buckets List() const {
        Buckets all;
        ForEach([&](int i, std::uint64_t n) { all.emplace_back(i, n); });
        return all;
    }

private:
    // Whole cache lines, so two threads never share one through arrays that happen to be neighbours.
    struct alignas(64) Line { std::uint64_t count[8] = {}; };
    static constexpr int kStep = 32, kMostNear = 512;

    NH_RARE bool AddOutside(int index, std::uint64_t n) {
        // Grow the array in steps of 32 to reach this bucket, unless that makes it too long.
        const int size = static_cast<int>(size_);
        int first = size ? first_ : index - kStep / 2, last = size ? first_ + size : first + kStep;
        while (index < first && last - first <= kMostNear) first -= kStep;
        while (index >= last && last - first <= kMostNear) last += kStep;
        if (last - first <= kMostNear) {
            std::unique_ptr<Line[]> wider(new Line[static_cast<std::size_t>(last - first) / 8]);
            std::copy_n(near_.get(), size_ / 8, wider.get() + (size ? first_ - first : 0) / 8);
            near_ = std::move(wider);
            size_ = static_cast<unsigned>(last - first);
            first_ = first;
            return Add(index, n);
        }
        if (!far_) far_.reset(new std::map<int, std::uint64_t>);
        std::uint64_t& count = (*far_)[index];
        const bool was_empty = count == 0;
        count += n;
        return was_empty;
    }

    std::unique_ptr<Line[]> near_;  // counts of the buckets first_, first_ + 1, ...
    int first_ = 0;
    unsigned size_ = 0;  // how many buckets near_ covers
    // The rest. Never holds a bucket that near_ covers, because near_ can't grow far enough to reach one.
    std::unique_ptr<std::map<int, std::uint64_t>> far_;
};

// A lock held for a few nanoseconds. Threads that can't get it try another copy before they wait.
class TinyLock {
public:
    bool Try() { return !held_.load(std::memory_order_relaxed) && !held_.exchange(true, std::memory_order_acquire); }
    // The same without ever calling a function, so the caller has no registers to save. May fail even if the lock is free.
    bool TryQuickly() {
#ifdef NH_ARM_SWAP
        static_assert(sizeof held_ == 1, "swpab swaps one byte");
        if (!kArmSwap || held_.load(std::memory_order_relaxed)) return false;
        unsigned char was_held;
        asm(".arch_extension lse\n\tswpab %w2, %w0, %1" : "=r"(was_held), "+Q"(reinterpret_cast<unsigned char&>(held_)) : "r"(1) : "memory");
        return !was_held;
#else
        return Try();
#endif
    }
    void Release() { held_.store(false, std::memory_order_release); }

private:
#ifdef NH_ARM_SWAP
    static inline const bool kArmSwap = getauxval(AT_HWCAP) & HWCAP_ATOMICS;
#endif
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
    explicit Histogram(Options o = {}, std::vector<double> classic_bounds = {})
        : zero_threshold_(o.zero_threshold),
          max_buckets_(o.max_buckets ? o.max_buckets : std::numeric_limits<std::size_t>::max()),
          schema_(o.schema) {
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
        // Look up the buckets first. On ARM, whatever comes after a lock or an acquire load has to wait for the last unlock.
        const int finest = detail::finest_index(v);  // for NaN it means nothing, and isn't used
        const std::size_t ordinary = detail::ordinary_bucket(classic_bounds_, v);
        if (more_.load(std::memory_order_relaxed)) ObserveShared(v, finest, ordinary);
        else ObserveIn(first_, nullptr, v, finest, ordinary);
    }

    // The total so far. Values recorded while it runs may be included or not, but each one counts fully or not at all.
    Snapshot Collect() const {
        Snapshot s;
        s.schema = schema_;
        s.zero_threshold = zero_threshold_;
        s.classic_bounds = classic_bounds_;
        s.classic_counts.resize(classic_bounds_.size());
        detail::Counts positive, negative;
        AddTo(s, positive, negative, first_);
        const Copy* more = more_.load(std::memory_order_acquire);
        for (unsigned i = 0; more && i < kMostCopies; ++i) AddTo(s, positive, negative, more[i]);
        s.positive = positive.List();
        s.negative = negative.List();
        while (more && s.positive.size() + s.negative.size() > max_buckets_ && s.schema > -4) {
            --s.schema;
            positive.Coarsen(1);
            negative.Coarsen(1);
            s.positive = positive.List();
            s.negative = negative.List();
        }
        s.count += s.zero_count;  // until now it held only the NaN values
        for (const auto* buckets : {&s.positive, &s.negative})
            for (const auto& [i, n] : *buckets) s.count += n;
        return s;
    }

    // How many copies of its counters this histogram has made. 1 unless threads crowd it.
    std::size_t Copies() const { return more_.load(std::memory_order_acquire) ? 1 + kMostCopies : 1; }

private:
    // Everything an ordinary value touches is in the first 64 bytes. There is no total: a scrape adds up the buckets.
    // Aligned to two cache lines, because processors often fetch lines in pairs.
    struct alignas(128) Copy {
        mutable detail::TinyLock lock;
        std::atomic<bool> waited_for{false};  // a thread found the lock taken since this was last cleared
        int schema = 0;
        double sum = 0;
        detail::Counts positive;
        std::size_t used = 0;  // buckets in use, positive and negative
        std::uint64_t zero_count = 0;

        std::unique_ptr<std::uint64_t[]> classic_counts;
        detail::Counts negative;
        std::uint64_t nan_count = 0;
        std::uint64_t collisions = 0;
        std::chrono::steady_clock::time_point counting_since;

        void Start(int start_schema, std::size_t classic_limits) {
            schema = start_schema;
            if (classic_limits) classic_counts.reset(new std::uint64_t[classic_limits + 1]());  // the last is for larger values
        }
    };
    static_assert(sizeof(Copy) == 128, "keep it to two cache lines");

    struct Release {
        const Copy& copy;
        ~Release() { copy.lock.Release(); }
    };

    // The copy this thread wanted is in use. Finds one that isn't and holds its lock.
    NH_RARE static Copy* FindFree(Copy* copy, Copy* more) {
        for (int round = 0;; ++round) {
            if (more) {
                const unsigned wanted = static_cast<unsigned>(copy - more);
                for (unsigned i = 1; i <= kMostCopies; ++i)
                    if (Copy& next = more[(wanted + i) % kMostCopies]; next.lock.Try()) return &next;
            } else {
                copy->waited_for.store(true, std::memory_order_relaxed);
                if (copy->lock.Try()) return copy;
            }
            detail::wait(round);
        }
    }

    // Called with the lock held, after another thread found it taken. True if that happens so often that threads lose
    // real time, so more memory is worth it: 64 collisions within 2 ms.
    // - Counted per millisecond, not per value, because a thread that has the lock often records dozens of values
    //   before another gets a turn. Per value, a crowd can look like a quiet histogram.
    // - Counted by whoever records next, not by the thread that waited, because that one may not get a turn for a while.
    //   If the system pauses the thread that has the lock, nobody records, so that counts as one collision, not many.
    NH_RARE static bool Crowded(Copy& c) {
        c.waited_for.store(false, std::memory_order_relaxed);
        if (++c.collisions < 64) return false;
        const auto now = std::chrono::steady_clock::now();
        const bool often = now - c.counting_since < std::chrono::milliseconds(2);
        c.collisions = 0;
        c.counting_since = now;
        return often;
    }

    // As many as the machine runs threads at once. More would only use memory.
    static inline const unsigned kMostCopies = std::min(64u, std::max(2u, std::thread::hardware_concurrency()));

    // Which copy to use first. By processor, two threads can only want the same one if they take turns on it.
    static unsigned Here() {
#if defined(NH_READ_CPU)
        // Linux keeps the number of the current processor in each thread's own memory. Reading it there saves a call.
        const auto* mine = reinterpret_cast<const volatile struct rseq*>(static_cast<const char*>(__builtin_thread_pointer()) + __rseq_offset);
        const int cpu = static_cast<int>(mine->cpu_id);  // negative if it isn't available
#elif defined(__linux__)
        const int cpu = sched_getcpu();
#else
        const int cpu = -1;
#endif
        const unsigned wanted = cpu >= 0 ? static_cast<unsigned>(cpu) : ThreadNumber();
        return wanted < kMostCopies ? wanted : wanted % kMostCopies;  // usually no division, which is slow
    }
    NH_RARE static unsigned ThreadNumber() {
        static std::atomic<unsigned> next{0};
        thread_local const unsigned number = next.fetch_add(1, std::memory_order_relaxed);
        return number;
    }

    // Not part of Observe, because calling a function makes the caller save registers, even for values that don't need it.
    NH_APART void ObserveShared(double v, int finest, std::size_t ordinary) {
        Copy* more = more_.load(std::memory_order_acquire);  // so that this thread sees the copies fully made
        ObserveIn(more[Here()], more, v, finest, ordinary);
    }

    // The usual case: the lock is free and the value belongs in a positive bucket that's already in use.
    // It calls nothing, so nothing is saved before the lock or loaded back after it.
    NH_INLINE void ObserveIn(Copy& c, Copy* more, double v, int finest, std::size_t ordinary) {
        if (!c.lock.TryQuickly()) return ObserveOther(&c, more, v, false);
        std::uint64_t* const count = c.positive.InUse(detail::coarser(finest, 8 - c.schema));
        // Not true for NaN either. A merge can be due from before: see Record.
        const bool usual = v > zero_threshold_ && count && c.used <= max_buckets_ && !c.waited_for.load(std::memory_order_relaxed);
        if (!usual) return ObserveOther(&c, more, v, true);
        c.sum += v;
        ++*count;
        if (c.classic_counts) ++c.classic_counts[ordinary];
        c.lock.Release();
    }

    // Every other case. `locked` says whether this thread already holds the lock of `copy`.
    NH_APART void ObserveOther(Copy* copy, Copy* more, double v, bool locked) {
        if (!locked && !copy->lock.Try()) copy = FindFree(copy, more);
        bool crowded;
        {
            const Release release{*copy};
            crowded = !more && copy->waited_for.load(std::memory_order_relaxed) && Crowded(*copy);
            Record(*copy, v);
        }
        if (crowded) MakeCopies();
    }

    void Record(Copy& c, double v) {
        c.sum += v;
        if (std::isnan(v)) { ++c.nan_count; return; }  // counted, but it belongs to no bucket
        if (c.classic_counts) ++c.classic_counts[detail::ordinary_bucket(classic_bounds_, v)];
        if (std::fabs(v) <= zero_threshold_) ++c.zero_count;
        else c.used += (v > 0 ? c.positive : c.negative).Add(bucket_index(v, c.schema));
        // At most one merge per call, like the Go client. If one wasn't enough, the next call continues,
        // even when its own value is near zero.
        if (c.used > max_buckets_ && c.schema > -4) Merge(c);
    }

    NH_RARE static void Merge(Copy& c) {
        --c.schema;
        c.positive.Coarsen(1);
        c.negative.Coarsen(1);
        c.used = c.positive.List().size() + c.negative.List().size();
    }

    NH_RARE void MakeCopies() {
        std::unique_ptr<Copy[]> more(new Copy[kMostCopies]);
        for (unsigned i = 0; i < kMostCopies; ++i) more[i].Start(schema_, classic_bounds_.size());
        Copy* none = nullptr;
        if (more_.compare_exchange_strong(none, more.get(), std::memory_order_acq_rel)) more.release();
    }

    static void AddTo(Snapshot& s, detail::Counts& positive, detail::Counts& negative, const Copy& c) {
        // Only copy while holding the lock, so a scrape hardly gets in the way. The adding up comes after.
        detail::Counts its_positive, its_negative;
        int schema;
        for (int round = 0; !c.lock.Try(); ++round) detail::wait(round);
        {
            const Release release{c};
            schema = c.schema;
            s.sum += c.sum;
            s.zero_count += c.zero_count;
            s.count += c.nan_count;
            for (std::size_t i = 0; i < s.classic_counts.size(); ++i) s.classic_counts[i] += c.classic_counts[i];
            its_positive.CopyFrom(c.positive);
            its_negative.CopyFrom(c.negative);
        }
        if (schema < s.schema) {
            positive.Coarsen(s.schema - schema);
            negative.Coarsen(s.schema - schema);
            s.schema = schema;
        }
        its_positive.AddTo(positive, schema - s.schema);
        its_negative.AddTo(negative, schema - s.schema);
    }

    // These never change after the constructor. Only more_ does, once: copies stay until the histogram is destroyed.
    std::vector<double> classic_bounds_;
    const double zero_threshold_;
    const std::size_t max_buckets_;
    const int schema_;
    std::atomic<Copy*> more_{nullptr};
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
    const auto add = [&](std::int64_t n) { varint(deltas, zigzag(n - previous)); previous = n; ++length; };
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
    if (!b.empty()) bytes(o, delta_field, deltas);  // "packed": one field with all the numbers, not a field for each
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
#undef NH_READ_CPU
#undef NH_ARM_SWAP
#undef NH_RARE
#undef NH_APART
#undef NH_INLINE
