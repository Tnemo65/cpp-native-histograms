// Version 0.1 of the library, kept only so the benchmark can compare with it. The one change is the namespace.
// The rules follow the public spec: https://prometheus.io/docs/specs/native_histograms/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nh01 {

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

// Number of the bucket that holds |v|. Bucket i covers (2^((i-1)/2^schema), 2^(i/2^schema)].
// v must not be NaN.
inline int bucket_index(double v, int schema) {
    static constexpr double kBounds[256] = {
#include "../../include/nh_bounds.inc"
    };
    const bool inf = std::isinf(v);
    if (inf) v = std::numeric_limits<double>::max();  // infinity gets its own bucket after the last real one
    int exp;
    const double frac = std::frexp(std::fabs(v), &exp);  // |v| = frac * 2^exp, with frac in [0.5, 1)
    int index;
    if (schema > 0) {
        // Coarser schemas use every 2^(8-schema)-th limit of the finest table.
        const int step = 1 << (8 - schema), n = 1 << schema;
        int lo = 0, hi = n;  // first limit that is >= frac
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (kBounds[mid * step] < frac) lo = mid + 1; else hi = mid;
        }
        index = lo + (exp - 1) * n;
    } else {
        if (frac == 0.5) --exp;  // an exact power of two belongs to the bucket below
        const int width = 1 << -schema;
        index = static_cast<int>(std::floor(static_cast<double>(exp + width - 1) / width));
    }
    return index + inf;
}

class Histogram {
public:
    // classic_bounds adds ordinary buckets beside the native ones, so existing dashboards keep working.
    explicit Histogram(Options o = {}, std::vector<double> classic_bounds = {}) : max_buckets_(o.max_buckets) {
        if (o.schema < -4 || o.schema > 8) throw std::invalid_argument("schema must be from -4 to 8");
        if (!(o.zero_threshold >= 0)) throw std::invalid_argument("zero_threshold must be 0 or more");
        if (!classic_bounds.empty() && classic_bounds.back() == std::numeric_limits<double>::infinity())
            classic_bounds.pop_back();  // the count of all values already covers it
        for (std::size_t i = 0; i < classic_bounds.size(); ++i)
            if (std::isnan(classic_bounds[i]) || (i && classic_bounds[i] <= classic_bounds[i - 1]))
                throw std::invalid_argument("classic bucket limits must be increasing");
        s_.schema = o.schema;
        s_.zero_threshold = o.zero_threshold;
        s_.classic_counts.resize(classic_bounds.size());
        s_.classic_bounds = std::move(classic_bounds);
    }

    // Records one value. Any thread may call it at any time.
    void Observe(double v) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++s_.count;
        s_.sum += v;
        if (std::isnan(v)) return;  // counted, but it belongs to no bucket
        const auto limit = std::lower_bound(s_.classic_bounds.begin(), s_.classic_bounds.end(), v);
        if (limit != s_.classic_bounds.end()) ++s_.classic_counts[limit - s_.classic_bounds.begin()];
        if (std::fabs(v) <= s_.zero_threshold) ++s_.zero_count;
        else ++(v > 0 ? s_.positive : s_.negative)[bucket_index(v, s_.schema)];
        // At most one merge per call, like the Go client. If one wasn't enough, the next call continues,
        // even when its own value is near zero.
        if (max_buckets_ && s_.positive.size() + s_.negative.size() > max_buckets_ && s_.schema > -4) {
            --s_.schema;
            merge_pairs(s_.positive);
            merge_pairs(s_.negative);
        }
    }

    Snapshot Collect() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return s_;
    }

private:
    // One schema lower, buckets 2k-1 and 2k together become bucket k. No count is lost.
    static void merge_pairs(Buckets& b) {
        Buckets wider;
        for (const auto& [i, n] : b) wider[i > 0 ? (i + 1) / 2 : i / 2] += n;
        b.swap(wider);
    }

    const std::size_t max_buckets_;
    mutable std::mutex mutex_;
    Snapshot s_;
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

}  // namespace nh01
