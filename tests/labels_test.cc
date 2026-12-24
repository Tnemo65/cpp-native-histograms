// Prometheus rejects a whole scrape if one label or help text isn't valid UTF-8. Such text must never get in.
#include <cstdio>

#include "nh_prometheus_cpp.h"

template <class F> bool rejected(F f) {
    try { f(); } catch (const std::invalid_argument&) { return true; }
    return false;
}

int main() {
    const std::string good[] = {"", "/a b", "\x7f", "caf\xc3\xa9", "\xc2\x80", "\xe0\xa0\x80", "\xed\x9f\xbf", "\xee\x80\x80",
                                "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf", std::string("a\0b", 3)};
    const std::string bad[] = {"caf\xe9",           // Latin-1
                               "\x80", "\xff",      // can't start a character
                               "\xc3", "\xe2\x82", "\xf0\x9f\x98", "\xc3(", "\xe2\x82(",  // cut short
                               "\xc0\xaf", "\xc1\xbf", "\xe0\x9f\xbf", "\xf0\x8f\xbf\xbf",  // longer than needed
                               "\xed\xa0\x80", "\xed\xbf\xbf",        // surrogates
                               "\xf4\x90\x80\x80", "\xf5\x80\x80\x80"};  // above U+10FFFF
    int wrong = 0;
    nh::HistogramFamily family("t_seconds", "Test.");
    const auto check = [&](const std::string& s, bool expected) {
        wrong += rejected([&] { family.Add({{"path", s}}); }) != expected;
        wrong += rejected([&] { nh::HistogramFamily("t_seconds", s); }) != expected;
    };
    for (const auto& s : good) check(s, false);
    for (const auto& s : bad) check(s, true);
    wrong += family.Collect()[0].metric.size() != std::size(good);  // a rejected label leaves nothing behind
    std::printf("%s: %zu good and %zu bad texts, %d handled wrongly\n", wrong ? "FAIL" : "PASS", std::size(good), std::size(bad), wrong);
    return wrong != 0;
}
