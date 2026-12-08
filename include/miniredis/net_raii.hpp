#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

namespace miniredis {

// Calls WSAStartup once (reference counted); the last instance calls
// WSACleanup. Safe to create from several owners (server + test clients).
class WinsockGuard {
public:
    WinsockGuard();
    ~WinsockGuard();

    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;

    bool ok() const { return ok_; }

private:
    bool ok_ = false;
};

// Owning handle for a SOCKET: closesocket() in the destructor, movable,
// not copyable. The move target is always left invalid (kInvalid).
class UniqueSocket {
public:
    static constexpr SOCKET kInvalid = INVALID_SOCKET;

    UniqueSocket() = default;
    explicit UniqueSocket(SOCKET s) : sock_(s) {}

    ~UniqueSocket() { reset(); }

    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    UniqueSocket(UniqueSocket&& other) noexcept : sock_(other.release()) {}

    UniqueSocket& operator=(UniqueSocket&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    SOCKET get() const { return sock_; }
    bool valid() const { return sock_ != kInvalid; }
    explicit operator bool() const { return valid(); }

    SOCKET release() {
        const SOCKET s = sock_;
        sock_ = kInvalid;
        return s;
    }

    void reset(SOCKET s = kInvalid) {
        if (valid()) {
            closesocket(sock_);
        }
        sock_ = s;
    }

private:
    SOCKET sock_ = kInvalid;
};

}  // namespace miniredis
