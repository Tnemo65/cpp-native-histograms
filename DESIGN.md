# Design: version 0.2

Updated 2026-12-25. Version 0.1 was built to be right, with one lock per histogram. This version keeps every check from 0.1 and makes recording fast when many threads share a histogram. The measurements are in [bench](bench/).

```
Observe(v) --> bucket number --> a free copy --> add 1, maybe merge --> Collect adds the copies up --> bytes --> Prometheus
```

The recording and the format are in [native_histogram.h](include/native_histogram.h), with no other library needed. Two more headers connect it to prometheus-cpp.

## Follow one value through

A request takes 0.0042 s, with 8 buckets per doubling (schema 3).

1. The bits of the number already hold its two parts: 0.0042 = 0.5376 x 2^-7.
2. The first limit at or above 0.5376 is number 1 (0.5453), so the bucket is 1 + (-7 - 1) x 8 = **-63**.
3. Bucket -63 covers 0.00390625 to 0.00425980. Its count goes up by 1.
4. At a scrape, buckets are sent as runs: "start at -63, length 1", then the counts.
5. Prometheus reports one value between 0.00390625 and 0.00425980. The check confirms it.

## Decisions, and why

| Decision | Why | Price |
|---|---|---|
| **Copy the bucket limits, don't calculate them** | 178 of Go's 256 limits differ from exact maths in their last bits, and the Prometheus server uses the same table. With calculated limits, 18% of the test values on or beside a limit landed in a different bucket from Go's | A 256-number table |
| **Use the number's own exponent, not a logarithm** | A logarithm can be one bucket off at the edges | None |
| **Find a native bucket with one read and one addition** | The range from 0.5 to 1 is cut into 512 cells, and none holds more than one limit. Adding the value's place in its cell carries into the bucket number exactly when it is past that limit. Nothing has to be guessed by the processor | A 4 KB table, shared by all histograms. That one look is enough is checked when compiling |
| **One table for every resolution** | The coarser tables are exact subsets of the finest | None |
| **Merge pairs of buckets when there are too many** | Bucket 2k-1 and 2k become bucket k exactly, so no count is lost | Less accurate after each merge |
| **At most one merge per record** | One call never does unbounded work, and it matches Go | Can be over the limit for a moment |
| **Write the format by hand** | Nobody has to add the protobuf library | We must prove the bytes are right. The Go comparison decodes them with the official library |

## Fast with many threads

```
quiet histogram:    all threads --> [ one copy of the counters ]

crowded histogram:  processor 0 --> [ copy 0 ]
                    processor 1 --> [ copy 1 ]  --> a scrape adds them all up
                    ...             plus the first copy, which keeps its counts
```

Most histograms in a service are quiet, and a few are used by every thread at once. So a histogram starts small, and pays for more memory only when threads really get in each other's way.

| Decision | Why | Price |
|---|---|---|
| **Extra copies only when threads collide often** (64 times within 2 ms) | 1,000 evenly used histograms stay small. The idea is public: [Striped64](https://github.com/apache/kudu/blob/master/src/kudu/util/striped64.h) does it for a single counter | A crowded histogram uses more memory, one copy per processor |
| **Count collisions per millisecond, not per value** | A thread that has the lock often records dozens of values before another gets a turn. Per value, a crowd looked quiet, and the extra copies were often never made | One look at the clock per 64 collisions |
| **A waiting thread raises a flag, and whoever records next counts it** | If only threads that got through counted, one thread that keeps the lock could hide the crowd. If the system pauses the thread that has the lock, nobody records, so that isn't mistaken for a crowd | One extra check per record |
| **Choose the copy by processor, not by thread** | Two threads can want the same copy only if they take turns on one processor | On systems other than Linux, it falls back to the thread |
| **A small lock per copy, not separate atomic counters** | One value changes a bucket, the sum and sometimes the resolution. With a lock they change together, so merging stays simple, and it costs one atomic operation instead of three or more | A thread can be paused while it has the lock. Others then use another copy |
| **No total is stored** | A scrape adds up the buckets, so the total can never disagree with them | A little more work per scrape |
| **Buckets sit next to each other in one array** | Finding a counter is one step, not a search. Values too far apart for the array go into a map | Some unused counters |
| **All that one record touches fits in 64 bytes, plus the counter itself** | That is one cache line. Copies are 128 bytes apart, so two threads never share a line by accident | Padding |
| **The usual record calls no functions** | A call makes the processor save registers and load them back. Merging, waiting and making copies are kept in functions of their own | Two ways to record, which must agree. The Go comparison covers both |
| **Ordinary limits are all compared, two at a time** | A processor often guesses the steps of a search wrong when values are spread out. With 11 limits, a record took 1.9 to 2.7 times less time that way | Up to 6% slower when nearly every value lands in the same bucket. Above 32 limits it is a normal search |
| **The processor number is read from the thread's own memory** | Linux keeps it there. That was 4% to 12% quicker than asking with a call when a histogram is crowded | Needs glibc 2.35 and GCC 11. Otherwise it asks with a call |
| **On ARM, the lock is taken with one instruction** | By default, GCC calls a helper function for it. One check at startup finds out if the processor has the instruction | A line of assembly. The race detector can't see into it, so that build uses the normal lock |
| **A scrape copies under the lock and adds up later** | Recording waits as little as possible | A scrape needs some memory for a moment |

**Where the floor is:** most of the time left in one record is the atomic operation of the lock. We looked at three ways past it:

| Idea | Why not |
|---|---|
| **A lock that one thread owns** and others must ask for | It wins a benchmark with one thread. But in a server, many threads use each histogram, and every scrape would have to interrupt the owner. Java [turned the same idea off](https://openjdk.org/jeps/374) |
| **Linux's restartable sequences** | They need assembly for each kind of processor, and can't help a quiet histogram, whose one copy is shared by all processors. In the RocksDB test, all recording together is a few percent of the time |
| **A weaker lock instruction on ARM** | A trade: 13% to 14% quicker over many histograms, but 20% slower for one thread on one histogram |

## What we took from other projects

| Project | What we learned | What we did |
|---|---|---|
| [CockroachDB's goodhistogram](https://github.com/cockroachdb/goodhistogram) (Go) | They found Prometheus's native histograms too slow for their database, and wrote their own: 20 ns per record instead of 132 on their machine. So this problem is real. Their table has 512 cells, so that one comparison is enough | Took the 512 cells. [Kendall Willets's way of counting digits](https://lemire.me/blog/2021/06/03/computing-the-number-of-digits-of-an-integer-even-faster/) then replaced the comparison with an addition |
| [RocksDB's own histogram](https://github.com/facebook/rocksdb/blob/main/monitoring/histogram.cc) | It keeps a copy per processor, and adds with a separate read and write. Two threads that meet on one copy can lose a count | Copies per processor, but with a lock, so nothing is lost |
| [OpenTelemetry C++](https://github.com/open-telemetry/opentelemetry-cpp/blob/main/sdk/src/metrics/aggregation/base2_exponential_histogram_indexer.cc) | It finds the bucket with a logarithm, and its own comment says that can be wrong near the limits | Kept the table. OpenTelemetry's histogram is now in the [benchmark](bench/) |
| [prometheus-cpp](https://github.com/jupp0r/prometheus-cpp) | Its users [asked for a way to remove a series](https://github.com/jupp0r/prometheus-cpp/issues/178), and it recently [stopped copying a family on every scrape](https://github.com/jupp0r/prometheus-cpp/pull/758) | Added `Remove`. Our text scrape had the same extra copy, which is gone |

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
| **Existing metrics can be sent in the binary format too** | It is quicker to write and smaller than text, and nothing about the metrics changes | Prometheus must ask for it, which `scrape_native_histograms: true` does |
| **Adding a series never waits for a scrape** | The lock on the family is held only while listing its histograms | None |
| **Removing a series waits for a scrape** that is copying the values | The scrape can then read the histograms without a lock on the family | `Remove` can take as long as that copy. Recording and `Add` never wait for it. A reference you kept to that histogram is no longer valid |
| **Compressed replies are optional** (`NH_GZIP`) | prometheus-cpp's own endpoint compresses, so leaving it out could increase traffic. Optional, because it needs zlib | Every file must be built with the same setting |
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
| Several copies at different resolutions | Adding them up gives exactly what one thread gives. No count ever falls between snapshots |
| 20 threads over 1,000 histograms, evenly | None makes extra copies |
| All of this on x86 and on ARM, which reorders memory more freely | Same results |
| 4 threads adding and recording through the add-on, while 1 removes series and 2 scrape in both formats, race detector on | Nothing lost, no races |
| The same values through the newest Go client (v1.25.0) | 0 different |
| Ordinary buckets against a plain search, for 0 to 70 limits | 0 different |
| p99 from a real Prometheus 3.17.0 | Within 1% of the truth |
| Same data through prometheus-cpp's endpoint and ours | Same 21 series and values, plus native. Tested with versions 1.0.2 and 2026-09-26 |
| Inside a real app ([weakforced](examples/weakforced/)) | All 57 series kept, and p99 within 2% |

**The checks can fail:** 13 versions broken on purpose are all caught. The checks also found real mistakes:

- We skipped the "too many buckets" check for values near zero, so 10 of 4,000 streams merged later than Go's.
- A label with invalid UTF-8 made Prometheus reject the whole scrape.
- When recording got faster, the rule for noticing a crowd stopped working. A new test caught it.
- The speed test used values that nearly all fell into the first ordinary bucket, so a slow search looked quick. It now also uses values spread over all the buckets.

## Not done yet

- Can't give a whole family fixed labels, or limit how many series it has
- `prometheus-cpp`'s "info" metrics are handled in the code but not tested
- No creation time is sent, which Go does send. The comparison leaves it out
- Speed was measured on GitHub's shared machines with 4 processors. Bigger machines are not tested
- Only the recording part of OpenTelemetry C++ was measured, with its default settings, not its whole library
- Tested only with g++ 13 on 64-bit Linux, x86 and ARM
