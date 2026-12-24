// Test helper for compare_go. Reads cases from standard input and writes our encoding of each to standard output.
// A case: int32 schema, uint32 max buckets, double zero threshold, uint32 split, uint32 n, n doubles,
// uint32 number of ordinary bucket limits, then those limits as doubles.
// It writes one snapshot after the first `split` values and one after all n, like two scrapes.
#include <cstdio>

#include "native_histogram.h"

template <class T> bool get(T& v) { return std::fread(&v, sizeof v, 1, stdin) == 1; }

int main() {
    const nh::Labels labels = {{"path", "/caf\u00e9 \"x\"\\\n"}, {"service", "a"}};
    std::int32_t schema;
    while (get(schema)) {
        std::uint32_t max_buckets, split, n;
        double zero_threshold;
        if (!get(max_buckets) || !get(zero_threshold) || !get(split) || !get(n)) return 1;
        std::vector<double> values(n);
        if (n && std::fread(values.data(), sizeof(double), n, stdin) != n) return 1;
        std::uint32_t limits;
        if (!get(limits)) return 1;
        std::vector<double> classic(limits);
        if (limits && std::fread(classic.data(), sizeof(double), limits, stdin) != limits) return 1;
        nh::Histogram h({schema, zero_threshold, max_buckets}, classic);
        std::string out;
        for (std::uint32_t i = 0; i <= n; ++i) {
            if (i == split) nh::append_family(out, "test_seconds", "Help text.", {{labels, h.Collect()}});
            if (i < n) h.Observe(values[i]);
        }
        nh::append_family(out, "test_seconds", "Help text.", {{labels, h.Collect()}});
        std::fwrite(out.data(), 1, out.size(), stdout);
    }
}
