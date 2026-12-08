#pragma once

#include "miniredis/kv_store.hpp"
#include "miniredis/net_raii.hpp"

#include <atomic>
#include <chrono>
#include <string>

namespace miniredis {

class CommandDispatcher;

// Single-client-at-a-time TCP server speaking RESP2.
// start() binds and listens (port 0 picks a free port, see port());
// run() blocks serving one connection after another until stop().
class TcpServer {
public:
    explicit TcpServer(KVStore& store,
                       std::string bindAddr = "127.0.0.1",
                       unsigned short port = 6380);
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    // Creates the listening socket, binds, listens. Returns false with an
    // error message on failure. Port 0 asks the OS for a free port.
    bool start(std::string& error);

    // The actual bound port (useful when constructed with port 0).
    unsigned short port() const { return port_; }

    // How often the serve loops purge expired keys (default: every second).
    void setPurgeInterval(std::chrono::milliseconds interval) {
        purgeInterval_ = interval;
    }

    // Blocking accept/serve loop. Returns promptly after stop() (select()
    // timeouts of 200 ms) or after a fatal socket error.
    void run();

    // Thread-safe: makes run() return and closes the listening socket so
    // a blocking accept() cannot hang forever.
    void stop();

    // Signal-handler-safe: stops every TcpServer in the process (Ctrl+C).
    static void requestGlobalStop();

private:
    bool shouldStop() const;
    void maybePurge();
    void serveClient(UniqueSocket client, CommandDispatcher& dispatcher);
    bool sendAll(SOCKET s, const std::string& data);
    void closeListen();

    KVStore& store_;
    std::string bindAddr_;
    unsigned short port_;
    WinsockGuard wsa_;
    UniqueSocket listenSock_;
    std::atomic<bool> stopped_{false};
    std::chrono::steady_clock::duration purgeInterval_ = std::chrono::seconds{1};
    std::chrono::steady_clock::time_point lastPurge_ = std::chrono::steady_clock::now();

    static std::atomic<bool> s_globalStop;
};

}  // namespace miniredis
