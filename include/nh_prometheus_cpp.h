// Adds native histograms to a service that already uses prometheus-cpp. Needs only prometheus-cpp's core library.
//
//   nh::HistogramFamily latency("request_seconds", "Request latency.");
//   nh::Histogram& h = latency.Add({{"path", "/"}}, {0.001, 0.01, 0.1, 1});  // keep this reference
//   h.Observe(0.0042);
//
//   nh::Response r = nh::Scrape(accept_header, {registry.get(), &latency});  // in your /metrics handler
#pragma once
#include <prometheus/check_names.h>
#include <prometheus/collectable.h>
#include <prometheus/labels.h>
#include <prometheus/metric_family.h>
#include <prometheus/text_serializer.h>

#include <atomic>
#include <iostream>
#include <locale>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>

#include "native_histogram.h"

namespace nh {

namespace detail {
inline bool valid_utf8(const std::string& s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto at = [&](std::size_t k) { return i + k < s.size() ? static_cast<unsigned char>(s[i + k]) : 0; };
        const int first = at(0), second = at(1);
        const std::size_t length = first < 0x80 ? 1 : first < 0xC2 ? 0 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : first < 0xF5 ? 4 : 0;
        if (length == 0) return false;
        for (std::size_t k = 1; k < length; ++k)
            if ((at(k) & 0xC0) != 0x80) return false;
        if ((first == 0xE0 && second < 0xA0) || (first == 0xF0 && second < 0x90)) return false;  // longer than needed
        if ((first == 0xED && second > 0x9F) || (first == 0xF4 && second > 0x8F)) return false;  // surrogate, or too large
        i += length;
    }
    return true;
}
}  // namespace detail

// Histograms that share a name. To prometheus-cpp it looks like any other collectable with ordinary buckets.
class HistogramFamily : public prometheus::Collectable {
public:
    HistogramFamily(std::string name, std::string help, Options options = {})
        : name_(std::move(name)), help_(std::move(help)), options_(options) {
        if (!prometheus::CheckMetricName(name_)) throw std::invalid_argument("invalid metric name: " + name_);
        if (!detail::valid_utf8(help_)) throw std::invalid_argument("help text isn't valid UTF-8: " + name_);
    }

    // Same labels, same histogram. The reference stays valid until you remove the histogram or the family is destroyed.
    // Throws std::invalid_argument for a label Prometheus would refuse, because one of those fails the whole scrape.
    // Every new set of labels is kept until you remove it, so don't use text that users can choose freely.
    // classic_bounds: the ordinary bucket limits your dashboards use today. Leave it empty if there are none.
    Histogram& Add(const prometheus::Labels& labels, std::vector<double> classic_bounds = {}) {
        for (const auto& [name, value] : labels) {
            if (!prometheus::CheckMetricName(name) || name.find(':') != std::string::npos || name == "le" || name.rfind("__", 0) == 0)
                throw std::invalid_argument("invalid label name: " + name);
            if (!detail::valid_utf8(value)) throw std::invalid_argument("value isn't valid UTF-8, label: " + name);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto& histogram = histograms_[labels];
        if (!histogram) {
            try { histogram = std::make_unique<Histogram>(options_, std::move(classic_bounds)); }
            catch (...) { histograms_.erase(labels); throw; }
        }
        return *histogram;
    }

    // Like prometheus-cpp's Family::Remove: stops sending this histogram and destroys it, so no thread may still be using it.
    // Does nothing if it isn't in this family. Waits for a scrape that is copying the family's values.
    void Remove(Histogram* histogram) {
        std::lock_guard<std::shared_mutex> no_scrape(removal_);
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = histograms_.begin(); it != histograms_.end(); ++it)
            if (it->second.get() == histogram) { histograms_.erase(it); return; }
    }

    // Ordinary buckets only. This is what a text scrape gets.
    std::vector<prometheus::MetricFamily> Collect() const override {
        std::vector<prometheus::MetricFamily> result(1);  // filled in place, because "return {family}" would copy every series
        prometheus::MetricFamily& family = result[0];
        family.name = name_;
        family.help = help_;
        family.type = prometheus::MetricType::Histogram;
        for (const auto& [labels, s] : Snapshots()) {
            prometheus::ClientMetric metric;
            for (const auto& [name, value] : labels) metric.label.push_back({name, value});
            metric.histogram.sample_count = s.count;
            metric.histogram.sample_sum = s.sum;
            std::uint64_t cumulative = 0;
            for (std::size_t i = 0; i < s.classic_bounds.size(); ++i)
                metric.histogram.bucket.push_back({cumulative += s.classic_counts[i], s.classic_bounds[i]});
            family.metric.push_back(std::move(metric));
        }
        return result;
    }

    // Native and ordinary buckets, in Prometheus's binary format.
    void AppendNative(std::string& out) const;

private:
    std::vector<std::pair<Labels, Snapshot>> Snapshots() const {
        // Nothing is removed while this runs, and adding never moves a histogram. So the second lock is only needed to list
        // them, and Add never waits for a scrape.
        std::shared_lock<std::shared_mutex> no_removal(removal_);
        std::vector<const std::pair<const prometheus::Labels, std::unique_ptr<Histogram>>*> list;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& entry : histograms_) list.push_back(&entry);
        }
        std::vector<std::pair<Labels, Snapshot>> all;
        all.reserve(list.size());
        for (const auto* entry : list) all.emplace_back(Labels(entry->first.begin(), entry->first.end()), entry->second->Collect());
        return all;
    }

    const std::string name_, help_;
    const Options options_;
    mutable std::shared_mutex removal_;  // shared by scrapes, taken alone to remove. Always taken before mutex_.
    mutable std::mutex mutex_;           // guards the map, not the recording of values
    std::map<prometheus::Labels, std::unique_ptr<Histogram>> histograms_;
};

namespace detail {
// prometheus-cpp prints numbers in its text format with 16 digits. Bucket limits and quantiles become labels,
// so sending all 17 here would rename a limit like 0.1 * 3 and cut its history in two.
inline double as_in_text(double v) {
    if (!std::isfinite(v)) return v;
    std::stringstream s;
    s.imbue(std::locale::classic());
    s.precision(std::numeric_limits<double>::max_digits10 - 1);
    s << v;
    s >> v;
    return v;
}

// The same for many numbers. Series share their limits, and converting each one again would take most of a scrape.
class AsInText {
public:
    double operator()(double v) {
        if (std::isnan(v)) return v;
        const auto [known, is_new] = known_.try_emplace(v);
        if (is_new) known->second = as_in_text(v);
        return known->second;
    }

private:
    std::map<double, double> known_;
};

// Any prometheus-cpp metric family in the binary format, unchanged in meaning.
inline void append_family(std::string& out, const prometheus::MetricFamily& f) {
    using Type = prometheus::MetricType;
    int type = 3;  // UNTYPED
    std::string name = f.name;
    switch (f.type) {
        case Type::Counter: type = 0; break;
        case Type::Gauge: type = 1; break;
        case Type::Summary: type = 2; break;
        case Type::Histogram: type = 4; break;
        case Type::Untyped: break;
        default: type = 1; name += "_info";  // MetricType::Info, which older versions don't have. Text does the same
    }
    std::string family = family_header(name, f.help, type);
    AsInText in_text;
    for (const auto& m : f.metric) {
        std::string metric, value;
        for (const auto& l : m.label) label(metric, l.name, l.value);
        int field = 5;
        switch (type) {
            case 0: field = 3; real(value, 1, m.counter.value); break;
            case 1:
                field = 2;
                real(value, 1, f.type == Type::Gauge ? m.gauge.value : 1);  // an info metric is always 1
                break;
            case 2:
                field = 4;
                number(value, 1, m.summary.sample_count);
                real(value, 2, m.summary.sample_sum);
                for (const auto& q : m.summary.quantile) {
                    std::string quantile;
                    real(quantile, 1, in_text(q.quantile));
                    real(quantile, 2, q.value);
                    bytes(value, 3, quantile);
                }
                break;
            case 4:
                field = 7;
                number(value, 1, m.histogram.sample_count);
                real(value, 2, m.histogram.sample_sum);
                for (const auto& b : m.histogram.bucket) classic_bucket(value, b.cumulative_count, in_text(b.upper_bound));
                break;
            default: real(value, 1, m.untyped.value);
        }
        bytes(metric, field, value);
        if (m.timestamp_ms) number(metric, 6, static_cast<std::uint64_t>(m.timestamp_ms));
        bytes(family, 4, metric);
    }
    finish_family(out, family);
}
}  // namespace detail

inline void HistogramFamily::AppendNative(std::string& out) const {
    auto all = Snapshots();
    detail::AsInText in_text;
    for (auto& [labels, s] : all)
        for (double& bound : s.classic_bounds) bound = in_text(bound);
    append_family(out, name_, help_, all);
}

struct Response { std::string content_type, body; };

// The answer to one scrape: binary with native histograms if the client prefers that, readable text if not.
// accept: the request's Accept header. sources: registries and histogram families. None may be null.
inline Response Scrape(const std::string& accept, const std::vector<const prometheus::Collectable*>& sources) {
    // Prometheus lists the formats it accepts from most to least wanted.
    const auto binary = accept.find("application/vnd.google.protobuf"), text = accept.find("text/plain");
    if (binary < text && accept.find("encoding=delimited", binary) != std::string::npos) {
        Response r{kContentType, {}};
        for (const auto* source : sources) {
            if (const auto* native = dynamic_cast<const HistogramFamily*>(source)) native->AppendNative(r.body);
            else for (const auto& family : source->Collect()) detail::append_family(r.body, family);
        }
        return r;
    }
    std::vector<prometheus::MetricFamily> families;
    bool have_native = false;
    for (const auto* source : sources) {
        have_native = have_native || dynamic_cast<const HistogramFamily*>(source);
        for (auto& family : source->Collect()) families.push_back(std::move(family));
    }
    // Only Prometheus-like clients name this version. A browser or curl shouldn't cause a warning.
    static std::atomic<bool> warned{false};
    if (have_native && accept.find("version=0.0.4") != std::string::npos && !warned.exchange(true))
        std::cerr << "native histograms: Prometheus asked for text, which can only carry ordinary buckets. "
                     "Set 'scrape_native_histograms: true' for this job in prometheus.yml.\n";
    return {"text/plain; version=0.0.4; charset=utf-8", prometheus::TextSerializer().Serialize(families)};
}

}  // namespace nh
