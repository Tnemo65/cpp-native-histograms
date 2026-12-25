# Native histograms for prometheus-cpp

Adds [Prometheus native histograms](https://prometheus.io/docs/specs/native_histograms/) to C++17 services that already use [prometheus-cpp](https://github.com/jupp0r/prometheus-cpp). You keep your counters, gauges and dashboards, and switch histograms one at a time.

**Why:** with ordinary histograms, you choose the buckets in advance. If the service then slows down past them, p99 is wrong exactly when you need it. Native histograms adjust their own buckets.

**In a real app:** PowerDNS's weakforced has 4 buckets per latency histogram. We ran it at six speeds with simulated traffic. Its own p99 was 22% to 543% too high, and native histograms were within 2%. Switching took 28 added lines and 34 removed ([details](examples/weakforced/)).

**Status:** version 0.1. Correct and tested, but not fast: each histogram has one lock. No outside users yet.

## Use it

Copy the four files in [include](include/) into your project, then:

```cpp
#include "nh_exposer.h"

nh::Exposer exposer("127.0.0.1:8080");           // instead of prometheus::Exposer
exposer.RegisterCollectable(registry);           // your existing registry, unchanged

auto latency = std::make_shared<nh::HistogramFamily>("request_seconds", "Request latency.");
exposer.RegisterCollectable(latency);
nh::Histogram& h = latency->Add({{"path", "/"}}, {0.001, 0.01, 0.1, 1});  // your old bucket limits
h.Observe(0.0042);
```

**If you have your own web server,** use `nh_prometheus_cpp.h` and call this in your `/metrics` handler:

```cpp
nh::Response r = nh::Scrape(accept_header, {registry.get(), latency.get()});  // gives content_type and body
```

Then add two lines to the job in `prometheus.yml` (needs Prometheus 3.8 or newer):

```yaml
scrape_native_histograms: true           # without this, Prometheus never asks for them
always_scrape_classic_histograms: true   # keeps the old buckets, so existing dashboards still work
```

If the first line is missing, the library prints one warning. If your Prometheus forwards its data with `remote_write`, also set `send_native_histograms: true` there, because it is off by default.

| File | What it's for | Needs |
|---|---|---|
| `native_histogram.h` + `nh_bounds.inc` | Recording, and Prometheus's binary format | Nothing |
| `nh_prometheus_cpp.h` | Families, and one function that answers a scrape | prometheus-cpp core |
| `nh_exposer.h` | A ready-made web endpoint | CivetWeb's C++ header |

## Know before you switch

- **You may not need this.** If p99 being up to about 50% off is fine, use about 18 buckets, each double the last, and Prometheus's own `convert_classic_histograms_to_nhcb` setting.
- **Three metrics disappear with `nh::Exposer`:** `exposer_transferred_bytes_total`, `exposer_scrapes_total` and `exposer_request_latencies`, which prometheus-cpp adds about itself. It also has no gzip or password support. `nh::Scrape` isn't affected.
- **Don't use the same metric name twice,** once in the registry and once here.
- **The old buckets need the second setting.** With only the first one, Prometheus drops them for these histograms.
- **`Add` throws `std::invalid_argument`** if a label or its value isn't valid, for example text that isn't UTF-8. One of those would make Prometheus reject the whole scrape. Metrics from your prometheus-cpp registry aren't checked.
- **Don't put free text from users in labels.** Every new value makes a new histogram, and it stays until you call `Remove`. There is no limit on how many.
- **NaN values** are counted, but go into no bucket. prometheus-cpp puts them in the first one. In both, one NaN makes the sum NaN from then on.
- **Give `Add` some ordinary bucket limits** unless every Prometheus that reads the service asks for native histograms. Without them, the others get only the count and the sum.
- Tested only with g++ 13 on 64-bit Linux, with prometheus-cpp 1.0.2 and its newest code (2026-09-26) and Prometheus 3.17.0.

## How it's tested

`bash tests/run_checks.sh`, then `bash tests/run_deep_checks.sh`. Saved output is in [tests/results.txt](tests/results.txt), and the reasons behind the design are in [DESIGN.md](DESIGN.md).

- Every field we send matches the official Go client (v1.22.0) in 507,685 cases.
- A real Prometheus gets the same series and values as from prometheus-cpp itself, plus the native ones.
- Copies broken on purpose are all caught.

[expected/](expected/) holds the Go client's answers, so you can test any other library with them.

## Licence

[MIT](LICENSE), with two exceptions:

- The bucket limits in `include/nh_bounds.inc` come from [client_golang](https://github.com/prometheus/client_golang), under the Apache License 2.0. If you copy the headers, keep [its licence and notice](third_party/client_golang/) with them.
- The patches in `examples/weakforced/` contain weakforced's code, so they are under [its licence](examples/weakforced/LICENSE.weakforced), GPL version 3. The library doesn't use them.
