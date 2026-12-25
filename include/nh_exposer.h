// A web endpoint that takes the place of prometheus::Exposer and also sends native histograms.
// Needs CivetWeb's C++ header, the web server prometheus-cpp uses. If you have your own web server,
// call nh::Scrape from nh_prometheus_cpp.h instead.
#pragma once
#include <CivetServer.h>

#include "nh_prometheus_cpp.h"

namespace nh {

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
        const Response r = Scrape(accept ? accept : "", sources);
        // One write. With two, the network code may hold back the end until the client confirms the start.
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: " + r.content_type +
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
