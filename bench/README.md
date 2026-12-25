# How fast is it?

Measured on 2026-12-25 on 7 of GitHub's machines with 5 kinds of processor, 4 processors each, at commit `8eb8b1f`. The rivals are the newest code of prometheus-cpp (`66b6155`) and OpenTelemetry C++ (`9995885`). The full output is in [results](results/).

**In short,** with both native and ordinary buckets on, against prometheus-cpp with the same 11 ordinary buckets:

- **One thread:** 2.9 to 4.0x faster when values are spread over the buckets, 1.4 to 3.5x when nearly all fall into one.
- **8 threads on one histogram:** 24 to 96x faster.
- **1,000 histograms used evenly:** 1.2 to 2.4x faster, because threads rarely meet there.
- **A real database, timing every read with 8 threads:** 3 to 12% more reads on Intel and AMD, 28 to 32% more on ARM. With 1 thread, no real difference.
- **The price:** more memory, up to about 4.7 KB for a crowded histogram on 4 processors, against 280 bytes.

## Recording a value

Ours with native and ordinary buckets, against prometheus-cpp:

| Times faster | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| One thread | 1.4x | 2.8x | 2.8x | 3.0x | 3.5x |
| One thread, values spread out | 3.0x | 2.9x | 3.7x | 3.2x | 4.0x |
| 8 threads, one histogram | 18 to 19x | 27x | 35x | 35x | 84 to 90x |
| 8 threads, one histogram, values spread out | 24 to 25x | 30x | 35x | 35x | 90 to 96x |
| 20 threads, one histogram | 19x | 28x | 34x | 40x | 95 to 96x |
| 8 threads, 1,000 histograms, 5% of them busy | 2.7x | 3.7x | 4.5x | 3.4x | 7.0x |
| 8 threads, 1,000 histograms, all used evenly | 1.2 to 1.3x | 1.4x | 1.3x | 1.4x | 2.4x |

Ours with native buckets only, against OpenTelemetry's exponential histogram:

| Times faster | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| One thread | 4.1x | 3.0x | 3.0x | 2.8x | 2.7 to 2.8x |
| One thread, values spread out | 4.1x | 3.0x | 3.0x | 2.8x | 2.7 to 2.8x |
| 8 threads, one histogram | 8.5 to 8.6x | 13x | 36x | 7.1x | 7.3 to 7.6x |
| 8 threads, one histogram, values spread out | 8.6x | 13x | 34x | 6.9x | 7.6 to 7.7x |
| 20 threads, one histogram | 9.3x | 14x | 43x | 7.8x | 6.7 to 7.0x |
| 8 threads, 1,000 histograms, 5% of them busy | 3.5 to 3.6x | 3.8x | 5.1x | 4.1x | 6.4 to 6.7x |
| 8 threads, 1,000 histograms, all used evenly | 2.0 to 2.1x | 2.0x | 1.7x | 1.7x | 1.6x |

"Values spread out" means they fall all over the 11 ordinary buckets. Otherwise nearly all of them fall into the first one, which is easy for a processor to guess and flatters prometheus-cpp. Real traffic is usually somewhere in between.

One thread, with values spread out:

| Nanoseconds, one thread | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| prometheus-cpp | 34.8 | 23.2 | 32.9 | 41.5 | 39.9 to 40.2 |
| OpenTelemetry | 38.4 | 21.0 | 24.0 | 31.6 | 26.0 |
| Ours, native + ordinary | 11.8 | 8.0 | 9.0 | 12.9 | 10.1 |
| Ours, native only | 9.3 | 6.9 | 8.1 | 11.2 | 9.4 to 9.5 |
| The test itself | 0.6 | 0.3 | 0.4 | 0.6 | 0.4 |

Where that time goes. The parts overlap, so they don't add up:

| Nanoseconds | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| Find the native bucket | 1.4 | 0.9 | 1.0 | 1.3 | 1.3 |
| Find 1 of 11 ordinary buckets | 2.9 to 3.0 | 1.6 | 2.6 | 3.3 | 3.5 |
| Take and free our lock | 4.3 | 4.4 | 6.5 | 8.2 | 8.0 |
| Take and free a `std::mutex` | 6.8 | 10.2 | 12.9 | 18.1 | 15.6 |
| **Whole recording, both kinds** | 9.3 to 9.4 | 7.5 | 8.8 | 12.3 | 10.0 |

## The slowest recordings

8 threads record into one histogram on 4 processors, so the system has to pause some of them. Across all machines, with and without constant scraping:

| | Half are faster than | 99% are faster than | 99.99% are faster than | The slowest of 12 million |
|---|---|---|---|---|
| prometheus-cpp | 63 ns to 1 µs | 21 to 42 µs | 68 to 191 µs | 2 to 6 ms |
| Ours | 30 to 50 ns | 31 to 60 ns | 160 to 457 ns | 3 to 12 ms |
| Recording nothing | 20 to 32 ns | 30 to 41 ns | 48 to 247 ns | 4 to 12 ms |

prometheus-cpp often puts a waiting thread to sleep, which costs microseconds. The single slowest recordings are the system pausing a thread: recording nothing at all shows the same.

## A real database

[The test](../examples/rocksdb/) reads from RocksDB with all data in memory and times every read. More reads per second than with prometheus-cpp:

| 8 threads | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| No timing at all | +7% to +8% | +7% | +18% | +11% | +35% to +39% |
| Reading the clock, no recording | +5% | +5% | +14% | +8% | +29% to +34% |
| **Ours, native + ordinary** | +3% to +4% | +4% | +12% | +7% | +28% to +32% |
| **Ours, native only** | +4% | +4% | +12% | +6% | +28% to +32% |
| prometheus-cpp a second time (noise) | +0% | +0% | +0% | +1% | +0% |

| 1 thread | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| No timing at all | +1% to +4% | +1% | +4% | +3% | +6% to +8% |
| Reading the clock, no recording | +0% to +2% | +1% | +2% | +2% | +1% to +3% |
| **Ours, native + ordinary** | +1% | -1% | +1% | +1% | +0% to +2% |
| **Ours, native only** | +0% | +0% | +1% | +1% | +1% to +2% |
| prometheus-cpp a second time (noise) | +0% | -1% | +0% | +1% | -1% to +1% |

"Reading the clock, no recording" is the best any library could do.

## Scrapes

One scrape of 1,000 histograms through a real web server, compressed, with the request Prometheus 3.17 sends:

| Processor time per scrape, ms | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| prometheus-cpp, as today (67 KB) | 23.2 to 23.4 | 12.4 | 15.8 | 21.2 | 19.8 |
| The same metrics from our endpoint (28 KB) | 2.0 | 1.1 | 1.6 | 2.1 | 2.0 to 2.1 |
| Ours, native (43 KB) | 2.8 | 1.7 | 2.3 | 3.0 | 2.5 to 2.6 |
| Ours, native + ordinary (58 KB) | 3.7 to 3.8 | 2.4 | 3.1 | 4.0 | 3.7 |

- **Your existing metrics get cheaper too.** Sent through our endpoint in Prometheus's binary format, the same metrics take 10 to 12 times less processor time. Part of that is a quicker compression setting.
- With native and ordinary buckets together, a scrape still takes 5 to 6 times less.

## Memory

| Bytes per histogram | Never used | Used | Shared by 20 threads at once |
|---|---|---|---|
| prometheus-cpp, 11 buckets | 280 to 288 | 280 to 288 | 280 to 288 |
| Ours, native only | 256 | 1,024 | 4,480 to 4,736 |

A crowded histogram gets one extra copy per processor, about 0.9 KB each and never more than 64. So on a machine with 64 processors, expect about 60 KB (calculated, not measured). Only crowded histograms pay this: with 50 busy ones among 1,000, exactly those 50 made copies. With 1,000 used evenly, none did.

## Before you quote these

- The tests do nothing but record, so the gain in a whole service is much smaller. The database test is the realistic one.
- GitHub's machines are shared and have 4 processors. Bigger machines weren't tested, and 8 or 20 threads are more than they can run at once.
- Only the part of OpenTelemetry that records was tested, with its default settings. It also keeps the lowest and highest value, and up to 160 buckets at the finest resolution that fits.
- Differences under about 7% can come from where the compiler happens to place the code.
- The compiler was g++ 13 with `-O2`.

## Run it yourself

`bash bench/run.sh <output folder>` on Ubuntu 24.04. The packages it needs are listed at the top of [run.sh](run.sh).
