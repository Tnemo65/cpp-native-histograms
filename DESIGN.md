# Design: version 0.1

Written 2026-12-24. This version has one lock per histogram. Its job is to be right, so faster versions have something to be checked against.

```
Observe(v) --> bucket number --> lock --> add 1, maybe merge --> Collect --> bytes --> Prometheus
```

The recording and the format are in [native_histogram.h](include/native_histogram.h), with no other library needed. Two more headers connect it to prometheus-cpp.

## Follow one value through

A request takes 0.0042 s, with 8 buckets per doubling (schema 3).

1. `frexp` splits it: 0.0042 = 0.5376 x 2^-7.
2. The first limit at or above 0.5376 is number 1 (0.5453), so the bucket is 1 + (-7 - 1) x 8 = **-63**.
3. Bucket -63 covers 0.00390625 to 0.00425980. Its count goes up by 1.
4. At a scrape, buckets are sent as runs: "start at -63, length 1", then the counts.
5. Prometheus reports one value between 0.00390625 and 0.00425980. The check confirms it.

## Decisions, and why

| Decision | Why | Price |
|---|---|---|
| **Copy the bucket limits, don't calculate them** | 178 of Go's 256 limits differ from exact maths in their last bits, and the Prometheus server uses the same table. With calculated limits, 18% of the test values on or beside a limit landed in a different bucket from Go's | A 256-number table |
| **Use the number's own exponent, not a logarithm** | A logarithm can be one bucket off at the edges | A short search on every record |
| **One table for every resolution** | The coarser tables are exact subsets of the finest | None |
| **One lock** | Easy to prove right. A scrape always adds up | Slow with many threads. A faster version comes later |
| **Merge pairs of buckets when there are too many** | Bucket 2k-1 and 2k become bucket k exactly, so no count is lost | Less accurate after each merge |
| **At most one merge per record** | One call never does unbounded work, and it matches Go | Can be over the limit for a moment |
| **Write the format by hand** | Nobody has to add the protobuf library | We must prove the bytes are right. The Go comparison decodes them with the official library |

## Living beside prometheus-cpp

```
your registry (counters, gauges, old histograms) --+
                                                   +--> nh::Scrape(Accept header) --> binary, with native buckets
nh::HistogramFamily (native + ordinary buckets) ---+                             \-> text, ordinary buckets only
```

| Decision | Why | Price |
|---|---|---|
| **Our family is a normal prometheus-cpp "collectable"** | Nothing in prometheus-cpp has to change, and its own endpoint can still serve our ordinary buckets | None |
| **One function answers a scrape** | It works with any web server. The real app we tried has its own | You pass the `Accept` header along |
| **One endpoint sends everything** | No second scrape job, so metrics keep their names and labels | We also have to write prometheus-cpp's metrics in the binary format |
| **Ordinary and native buckets share one lock** | They always describe the same values | A little more work per record |
| **Bucket limits are sent with 16 digits, like prometheus-cpp's text** | With all 17, a limit like 0.1 x 3 gets a new label and its history is cut in two. The test catches this | The label can differ from the exact limit in the last digit |
| **One warning if Prometheus asks for text** | Native histograms would be missing without any error. Browsers and curl don't trigger it | It goes to standard error, and can't see other causes |

## How we know it's right

Inside Ubuntu, run `bash tests/run_checks.sh`, then `bash tests/run_deep_checks.sh` for the detectors and the broken copies. Saved output is in [results.txt](tests/results.txt).

| Check | Result |
|---|---|
| Same values through our code and the official Go client (v1.22.0), every field we send compared | 507,685 cases, 0 different |
| The same with memory and undefined-behaviour checks on | 0 different, nothing reported |
| 8 threads recording while another takes snapshots, with the race detector on | Nothing lost, no races |
| 4 threads adding and recording through the add-on, while 2 scrape in both formats, race detector on | Nothing lost, no races |
| p99 from a real Prometheus 3.17.0 | Within 1% of the truth |
| Same data through prometheus-cpp's endpoint and ours | Same 21 series and values, plus native. Tested with versions 1.0.2 and 2026-09-26 |
| Inside a real app ([weakforced](examples/weakforced/)) | All 57 series kept, and p99 within 2% |

**The comparison can fail:** five copies broken on purpose were all caught. It also found a real mistake: we skipped the "too many buckets" check for values near zero, so 10 of 4,000 streams merged later than Go's.

## Not done yet

- Can't remove a histogram from a family, or give a whole family fixed labels
- `prometheus-cpp`'s "info" metrics are handled in the code but not tested
- No creation time is sent, which Go does send. The comparison leaves it out
- Not compared with newer Go clients. The newest is v1.25.0
- Speed hasn't been measured or improved
- Tested only with g++ 13 on 64-bit Linux
