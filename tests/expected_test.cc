// Checks our bucket numbers against expected/bucket_index.csv, which holds the official Go client's answers.
// Any C++ library can be checked the same way: replace the call to nh::bucket_index.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>

#include "native_histogram.h"

int main(int argc, char** argv) {
    std::FILE* f = argc > 1 ? std::fopen(argv[1], "r") : nullptr;
    if (!f) { std::puts("usage: expected_test expected/bucket_index.csv"); return 1; }
    char line[200];
    int rows = 0, wrong = 0;
    if (!std::fgets(line, sizeof line, f)) return 1;  // column names
    while (std::fgets(line, sizeof line, f)) {
        int schema, want;
        std::uint64_t bits;
        double v;
        if (std::sscanf(line, "%d,%" SCNx64 ",%*[^,],%d", &schema, &bits, &want) != 3) { std::printf("bad line: %s", line); return 1; }
        std::memcpy(&v, &bits, 8);
        ++rows;
        const int got = nh::bucket_index(v, schema);
        if (got != want && ++wrong <= 5) std::printf("schema %d, value %.17g: ours %d, Go %d\n", schema, v, got, want);
    }
    std::printf("%s: %d values, %d in a different bucket from the Go client\n", wrong || !rows ? "FAIL" : "PASS", rows, wrong);
    return wrong || !rows;
}
