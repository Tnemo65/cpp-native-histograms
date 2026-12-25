# Timing every read of a real database

[RocksDB](https://rocksdb.org) is a database that runs inside a program. This test reads random keys from it and records how long every read took. All data fits in its memory cache, so reads are quick and the cost of measuring them shows.

More reads per second than with prometheus-cpp, 8 threads sharing one histogram:

| 8 threads | AMD EPYC 7763 | AMD EPYC 9V45 | Intel Xeon 6975P-C | Intel Xeon 8573C | ARM Neoverse N2 |
|---|---|---|---|---|---|
| No timing at all | +7% to +8% | +7% | +18% | +11% | +35% to +39% |
| Reading the clock, no recording | +5% | +5% | +14% | +8% | +29% to +34% |
| **Ours, native + ordinary** | +3% to +4% | +4% | +12% | +7% | +28% to +32% |
| **Ours, native only** | +4% | +4% | +12% | +6% | +28% to +32% |
| prometheus-cpp a second time (noise) | +0% | +0% | +0% | +1% | +0% |

- **With 8 threads,** prometheus-cpp's histogram costs most of the speed lost to timing. Ours costs almost none of it, and the clock itself is most of what's left.
- **With 1 thread,** there is no real difference (-1 to 2%). One read takes 1,500 to 2,700 ns, and recording it takes about 10.
- Reads that go to a disk are far slower, so there the difference would be too small to see.

How it was measured, and the numbers for 1 and 20 threads, are in [bench](../../bench/).
