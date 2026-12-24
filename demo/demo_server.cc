// Demo only: a tiny web server with fixed data. Usage: demo_server <port>
//   /metrics  native histograms, from our library
//   /classic  the same data in ordinary buckets, tuned to the normal day
// Prints the true p99 of each case, so a checker can compare Prometheus's answer with the truth.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "native_histogram.h"

int main(int argc, char** argv) {
    const int port = argc > 1 ? std::atoi(argv[1]) : 9101;
    std::signal(SIGPIPE, SIG_IGN);

    nh::Histogram one;
    one.Observe(0.0042);

    // A 1 ms service, then the same service 4x and 20x slower. One million requests each.
    std::mt19937_64 rng(1);
    std::lognormal_distribution<double> latency(std::log(0.001), 0.3);
    std::vector<double> normal(1000000);
    for (double& v : normal) v = latency(rng);
    std::vector<double> sorted = normal;
    std::sort(sorted.begin(), sorted.end());
    // 11 ordinary limits, evenly spread over the normal day's 0.1% to 99.95% range: a well-tuned set.
    std::vector<double> limits;
    const double lo = sorted[1000], hi = sorted[999500];
    for (int i = 0; i < 11; ++i) limits.push_back(lo * std::pow(hi / lo, i / 10.0));

    std::vector<std::pair<nh::Labels, nh::Snapshot>> series;
    std::string classic = "# TYPE request_seconds histogram\n";
    char line[200];
    for (const auto& [name, slower] : {std::pair<const char*, int>{"normal", 1}, {"4x_slower", 4}, {"20x_slower", 20}}) {
        nh::Histogram h;
        double sum = 0;
        for (double v : normal) { h.Observe(v * slower); sum += v * slower; }
        series.push_back({{{"day", name}}, h.Collect()});
        for (double limit : limits) {
            const auto n = std::upper_bound(sorted.begin(), sorted.end(), limit / slower) - sorted.begin();
            std::snprintf(line, sizeof line, "request_seconds_bucket{day=\"%s\",le=\"%.17g\"} %ld\n", name, limit, long(n));
            classic += line;
        }
        std::snprintf(line, sizeof line,
                      "request_seconds_bucket{day=\"%s\",le=\"+Inf\"} 1000000\nrequest_seconds_count{day=\"%s\"} 1000000\n"
                      "request_seconds_sum{day=\"%s\"} %.17g\n", name, name, name, sum);
        classic += line;
        std::printf("true_p99 %s %.17g\n", name, sorted[989999] * slower);
    }
    std::string native;
    nh::append_family(native, "one_value_seconds", "A single recorded value.", {{{}, one.Collect()}});
    nh::append_family(native, "request_seconds", "Simulated request latency.", series);

    const int server = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this machine only
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof address) || listen(server, 16)) {
        std::perror("listen");
        return 1;
    }
    std::puts("ready");
    std::fflush(stdout);
    for (;;) {
        const int client = accept(server, nullptr, nullptr);
        if (client < 0) continue;
        std::string request;
        char buffer[4096];
        ssize_t n;
        while (request.find("\r\n\r\n") == std::string::npos && (n = read(client, buffer, sizeof buffer)) > 0)
            request.append(buffer, n);
        const bool want_classic = request.rfind("GET /classic", 0) == 0;
        const std::string& body = want_classic ? classic : native;
        const std::string response = std::string("HTTP/1.1 200 OK\r\nContent-Type: ") +
            (want_classic ? "text/plain; version=0.0.4" : nh::kContentType) +
            "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        for (std::size_t sent = 0; sent < response.size();) {
            const ssize_t w = write(client, response.data() + sent, response.size() - sent);
            if (w <= 0) break;
            sent += static_cast<std::size_t>(w);
        }
        close(client);
    }
}
