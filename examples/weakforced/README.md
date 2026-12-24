# Tried in a real app: weakforced

[weakforced](https://github.com/PowerDNS/weakforced) is PowerDNS's login-abuse server. It uses prometheus-cpp with its own web server, and its latency histograms have 4 bucket limits: 1 ms, 10 ms, 100 ms and 1 s.

**The change:** 28 lines added and 34 removed, in 4 files ([change.patch](change.patch)), plus three of our files copied into `common/`. All 57 existing metric series keep the same names and labels.

**The result:** p99 of its response time, for 6,000 logins per case, read from a real Prometheus.

| | True | Native | Its own 4 buckets | 18 doubling buckets |
|---|---|---|---|---|
| Median 1 ms | 5.4 ms | 5.4 (0%) | 9.9 (+83%) | 5.6 (+13%) |
| Median 3 ms | 8.1 ms | 8.1 (0%) | 9.9 (+22%) | 11.4 (+40%) |
| Median 5 ms | 13.2 ms | 13.2 (+1%) | 84.6 (+543%) | 13.8 (+5%) |
| Median 7.5 ms | 19.7 ms | 19.9 (+1%) | 97.1 (+393%) | 24.7 (+26%) |
| Median 20 ms | 50.4 ms | 51.0 (+1%) | 99.1 (+96%) | 51.1 (+2%) |
| Median 30 ms | 75.9 ms | 77.0 (+1%) | 99.3 (+31%) | 97.7 (+30%) |

"True" is for the app with native histograms. The 18-bucket app timed the same logins itself, so its errors are against its own true p99, which can differ a little.

- **What an engineer would see:** when the service goes from a 5 ms to a 20 ms median, p99 rises almost 4x, from 13 to 50 ms. The graph from its own buckets rises only 17%, from 85 to 99 ms.
- **How wrong its own buckets are depends on luck:** 22% to 543% too high here, depending on where p99 falls between two limits. We chose the speeds, so don't quote 543% alone.
- **The fair rival:** 18 doubling buckets are 2% to 40% too high. Prometheus's free conversion setting gives the same answers.

**How it was measured:** commit 50fa74b (2026-12-14), with the traffic simulated. Each login tells the app how long to wait, like a slow database would. The true p99 comes from test copies that also write down every value they record ([log_values.patch](log_values.patch)). Trackalert, a second program in the same project, wasn't built, and weakforced's own tests weren't run. Nothing has been sent to PowerDNS.

**Rerun it:** [build.sh](build.sh) builds the three copies from the patches here, then prints the command for [check.py](check.py). Saved output is in [results.txt](results.txt).

**Licence:** the three patches contain weakforced's code, so they are under its licence, [GPL version 3](LICENSE.weakforced). The scripts here are MIT, like the rest of this repository.
