#include "miniredis/tcp_server.hpp"

#include "miniredis/command_dispatcher.hpp"
#include "miniredis/resp.hpp"

#include <charconv>
#include <mutex>
#include <vector>

namespace miniredis {

// ---------------------------------------------------------------------------
// WinsockGuard: reference-counted WSAStartup/WSACleanup
// ---------------------------------------------------------------------------

namespace {

std::mutex& wsaMutex() {
    static std::mutex m;
    return m;
}

int& wsaRefCount() {
    static int count = 0;
    return count;
}

}  // namespace

WinsockGuard::WinsockGuard() {
    std::lock_guard<std::mutex> lock(wsaMutex());
    if (wsaRefCount() == 0) {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) == 0) {
            ok_ = true;
        }
    } else {
        ok_ = true;  // already initialized
    }
    if (ok_) {
        ++wsaRefCount();
    }
}

WinsockGuard::~WinsockGuard() {
    if (!ok_) {
        return;
    }
    std::lock_guard<std::mutex> lock(wsaMutex());
    if (--wsaRefCount() == 0) {
        WSACleanup();
    }
}

std::atomic<bool> TcpServer::s_globalStop{false};

// ---------------------------------------------------------------------------
// TcpServer
// ---------------------------------------------------------------------------

TcpServer::TcpServer(KVStore& store, std::string bindAddr, unsigned short port)
    : store_(store), bindAddr_(std::move(bindAddr)), port_(port) {}

TcpServer::~TcpServer() {
    closeListen();
}

void TcpServer::closeListen() {
    listenSock_.reset();
}

bool TcpServer::shouldStop() const {
    return stopped_.load(std::memory_order_relaxed) ||
           s_globalStop.load(std::memory_order_relaxed);
}

void TcpServer::requestGlobalStop() {
    s_globalStop.store(true, std::memory_order_relaxed);
}

void TcpServer::stop() {
    stopped_.store(true, std::memory_order_relaxed);
    closeListen();  // unblocks a blocked accept() immediately
}

void TcpServer::maybePurge() {
    const auto now = std::chrono::steady_clock::now();
    if (now - lastPurge_ >= purgeInterval_) {
        lastPurge_ = now;
        store_.purgeExpired();
    }
}

bool TcpServer::start(std::string& error) {
    if (!wsa_.ok()) {
        error = "WSAStartup failed";
        return false;
    }

    UniqueSocket s(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!s.valid()) {
        error = "socket() failed: " + std::to_string(WSAGetLastError());
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port_);
    if (inet_pton(AF_INET, bindAddr_.c_str(), &addr.sin_addr) != 1) {
        error = "invalid bind address: " + bindAddr_;
        return false;
    }

    if (bind(s.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        error = "bind() failed: " + std::to_string(WSAGetLastError());
        return false;
    }

    if (listen(s.get(), SOMAXCONN) == SOCKET_ERROR) {
        error = "listen() failed: " + std::to_string(WSAGetLastError());
        return false;
    }

    // Resolve the real port (needed when constructed with port 0).
    sockaddr_in bound{};
    int boundLen = sizeof(bound);
    if (getsockname(s.get(), reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0) {
        port_ = ntohs(bound.sin_port);
    }

    listenSock_ = std::move(s);
    return true;
}

bool TcpServer::sendAll(SOCKET sock, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int n = ::send(sock, data.data() + sent,
                             static_cast<int>(data.size() - sent), 0);
        if (n == SOCKET_ERROR || n == 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

void TcpServer::run() {
    std::vector<char> buf(64 * 1024);

    while (!shouldStop()) {
        maybePurge();

        // Wait for a connection with a timeout so stop() cannot hang us.
        fd_set readSet;
        FD_ZERO(&readSet);
        if (!listenSock_.valid()) {
            break;  // stopped and listening socket already closed
        }
        FD_SET(listenSock_.get(), &readSet);
        timeval tv{0, 200 * 1000};  // 200 ms
        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready == SOCKET_ERROR || ready == 0) {
            continue;
        }

        sockaddr_in clientAddr{};
        int clientLen = sizeof(clientAddr);
        SOCKET clientRaw = accept(listenSock_.get(),
                                  reinterpret_cast<sockaddr*>(&clientAddr), &clientLen);
        if (clientRaw == INVALID_SOCKET) {
            continue;
        }
        UniqueSocket client(clientRaw);

        // Serve exactly one client; the next accept happens after it leaves.
        CommandDispatcher dispatcher(store_);
        serveClient(std::move(client), dispatcher);
    }
}

void TcpServer::serveClient(UniqueSocket client, CommandDispatcher& dispatcher) {
    RespParser parser;
    std::vector<char> buf(64 * 1024);

    while (!shouldStop()) {
        maybePurge();

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(client.get(), &readSet);
        timeval tv{0, 200 * 1000};
        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready == SOCKET_ERROR) {
            break;
        }
        if (ready == 0) {
            continue;  // idle; re-check shouldStop()
        }

        const int n = recv(client.get(), buf.data(), static_cast<int>(buf.size()), 0);
        if (n <= 0) {
            break;  // disconnect or error, possibly mid-command: just drop it
        }
        parser.feed(std::string_view(buf.data(), static_cast<std::size_t>(n)));

        while (true) {
            const auto result = parser.next();
            if (result.status == RespParser::Status::NeedMore) {
                break;
            }
            if (result.status == RespParser::Status::Error) {
                // Reject the client, but tell it why first.
                sendAll(client.get(), RespValue::error("ERR " + result.error).serialize());
                return;  // closes the socket via RAII
            }
            const RespValue reply = dispatcher.executeTyped(result.args);
            if (!sendAll(client.get(), reply.serialize())) {
                return;
            }
        }
    }
}

}  // namespace miniredis
