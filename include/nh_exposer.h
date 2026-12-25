// A web endpoint that takes the place of prometheus::Exposer and also sends native histograms.
// Needs CivetWeb's C++ header, the web server prometheus-cpp uses. If you have your own web server,
// call nh::Scrape from nh_prometheus_cpp.h instead.
//
// #define NH_GZIP before including this, and link zlib (-lz), to compress replies for clients that accept it.
#pragma once
#include <CivetServer.h>

#ifdef NH_GZIP
#include <zlib.h>
#endif

#include "nh_prometheus_cpp.h"

namespace nh {

#ifdef NH_GZIP
namespace detail {
// Empty if zlib fails. The reply is then sent as it is.
inline std::string gzip(const std::string& body) {
    z_stream z{};
    if (deflateInit2(&z, Z_BEST_SPEED, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    std::string out(deflateBound(&z, body.size()), '\0');
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(body.data()));
    z.avail_in = static_cast<uInt>(body.size());
    z.next_out = reinterpret_cast<Bytef*>(&out[0]);
    z.avail_out = static_cast<uInt>(out.size());
    const bool finished = deflate(&z, Z_FINISH) == Z_STREAM_END;
    out.resize(finished ? z.total_out : 0);
    deflateEnd(&z);
    return out;
}
}  // namespace detail
#endif

class Exposer : private CivetHandler {
public:
    explicit Exposer(const std::string& bind_address, const std::string& uri = "/metrics")
        : Exposer(std::make_shared<CivetServer>(
                      std::vector<std::string>{"listening_ports", bind_address, "num_threads", "2"}), uri) {}
    // Shares a server that other handlers already use.
    explicit Exposer(std::shared_ptr<CivetServer> server, const std::string& uri = "/metrics")
        : server_(std::move(server)), uri_(uri) {
        server_->addHandler(uri_, this);
    }
    ~Exposer() override { server_->removeHandler(uri_); }
    Exposer(const Exposer&) = delete;
    Exposer& operator=(const Exposer&) = delete;

    // Takes a prometheus::Registry or an nh::HistogramFamily. Once it is destroyed, it is simply left out.
    void RegisterCollectable(const std::weak_ptr<prometheus::Collectable>& collectable) {
        std::lock_guard<std::mutex> lock(mutex_);
        collectables_.push_back(collectable);
    }

private:
    bool handleGet(CivetServer*, mg_connection* connection) override {
        std::vector<std::shared_ptr<prometheus::Collectable>> alive;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& weak : collectables_)
                if (auto collectable = weak.lock()) alive.push_back(std::move(collectable));
        }
        std::vector<const prometheus::Collectable*> sources;
        for (const auto& collectable : alive) sources.push_back(collectable.get());
        const char* accept = mg_get_header(connection, "Accept");
        Response r = Scrape(accept ? accept : "", sources);
        std::string encoding;
#ifdef NH_GZIP
        const char* accept_encoding = mg_get_header(connection, "Accept-Encoding");
        if (accept_encoding && std::strstr(accept_encoding, "gzip")) {
            std::string smaller = detail::gzip(r.body);
            if (!smaller.empty()) {
                r.body = std::move(smaller);
                encoding = "\r\nContent-Encoding: gzip";
            }
        }
#endif
        // One write. With two, the network code may hold back the end until the client confirms the start.
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: " + r.content_type + encoding +
                                  "\r\nContent-Length: " + std::to_string(r.body.size()) + "\r\n\r\n" + r.body;
        mg_write(connection, reply.data(), reply.size());
        return true;
    }

    std::shared_ptr<CivetServer> server_;
    const std::string uri_;
    std::mutex mutex_;
    std::vector<std::weak_ptr<prometheus::Collectable>> collectables_;
};

}  // namespace nh
