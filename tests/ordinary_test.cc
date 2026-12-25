// Ordinary buckets: the quick way of finding one must agree with a plain search, for every number of limits.
#include <cstdio>

#include "native_histogram.h"

int main() {
    const double inf = std::numeric_limits<double>::infinity();
    int cases = 0, wrong = 0;
    for (int n = 0; n <= 70; ++n) {
        std::vector<double> limits;
        for (int i = 0; i < n; ++i) limits.push_back((i - 5) * 0.1);
        std::vector<double> values = {0, -0.0, -inf, inf, std::nan("")};
        for (double limit : limits) for (double v : {std::nextafter(limit, -inf), limit, std::nextafter(limit, inf)}) values.push_back(v);
        for (double v : values) {
            std::size_t expected = 0;
            while (expected < limits.size() && limits[expected] < v) ++expected;
            ++cases;
            wrong += nh::detail::ordinary_bucket(limits, v) != expected;
        }
    }
    std::printf("%s: ordinary buckets, %d cases, %d different\n", wrong ? "FAIL" : "PASS", cases, wrong);
    return wrong != 0;
}
