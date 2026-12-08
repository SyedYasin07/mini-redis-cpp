#include "test_framework.hpp"

#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"
#include "miniredis/net_raii.hpp"
#include "miniredis/tcp_server.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

using namespace miniredis;

namespace {

using namespace std::chrono_literals;

// One server per test: port 0 (OS-assigned), run() on its own thread.
struct ServerFixture {
    KVStore store;
    TcpServer server{store, "127.0.0.1", 0};
    std::thread runner;

    ServerFixture() {
        std::string error;
        CHECK(server.start(error));
        CHECK(server.port() != 0);  // real port was resolved
        runner = std::thread([this] { server.run(); });
    }

    ~ServerFixture() {
        server.stop();
        if (runner.joinable()) {
            runner.join();  // returns within one 200 ms select timeout
        }
    }
};

// Minimal blocking RESP client reading one value at a time.
class Client {
public:
    explicit Client(unsigned short port) {
        sock_ = UniqueSocket(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        CHECK(sock_.valid());
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        CHECK_EQ(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr), 1);
        CHECK_EQ(connect(sock_.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    }

    void send(const std::string& bytes) {
        std::size_t sent = 0;
        while (sent < bytes.size()) {
            const int n = ::send(sock_.get(), bytes.data() + sent,
                                 static_cast<int>(bytes.size() - sent), 0);
            CHECK(n != SOCKET_ERROR);
            CHECK(n > 0);
            sent += static_cast<std::size_t>(n);
        }
    }

    std::string readByte() {
        char c = 0;
        int n = 0;
        do {
            n = recv(sock_.get(), &c, 1, 0);
        } while (n < 0 && WSAGetLastError() == WSAEINTR);
        CHECK_EQ(n, 1);
        return std::string(1, c);
    }

    std::string readLine() {
        std::string line;
        while (true) {
            const std::string c = readByte();
            line += c;
            if (c == "\n") {
                break;
            }
        }
        return line.substr(0, line.size() - 2);  // strip CRLF
    }

    std::string readExact(std::size_t count) {
        std::string out;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out += readByte();
        }
        return out;
    }

    // Reads one complete RESP value, returns the raw payload (without the
    // type prefix or framing). Null bulk is returned as nullopt.
    std::optional<std::string> readValue() {
        const std::string prefix = readByte();
        const std::string line = readLine();

        if (prefix == "$") {
            long long len = 0;
            CHECK_EQ(std::sscanf(line.c_str(), "%lld", &len), 1);
            if (len == -1) {
                return std::nullopt;
            }
            CHECK(len >= 0);
            const std::string data = readExact(static_cast<std::size_t>(len));
            CHECK_EQ(readByte(), "\r");
            CHECK_EQ(readByte(), "\n");
            return data;
        }
        return line;  // simple string, error, or integer payload
    }

    std::optional<std::string> readReply() { return readValue(); }

    // True when the server closed the connection (recv 0).
    bool closedByServer() {
        char c = 0;
        const int n = recv(sock_.get(), &c, 1, 0);
        return n == 0;
    }

private:
    WinsockGuard wsa_;
    UniqueSocket sock_;
};

std::string makeCommand(const std::vector<std::string>& args) {
    std::string out = "*" + std::to_string(args.size()) + "\r\n";
    for (const auto& a : args) {
        out += "$" + std::to_string(a.size()) + "\r\n" + a + "\r\n";
    }
    return out;
}

struct FakeClock {
    KVStore::TimePoint now{KVStore::TimePoint{1000s}};
    KVStore::ClockFn fn() { return [this] { return now; }; }
    void advance(std::chrono::seconds d) { now += d; }
};

}  // namespace

TEST_CASE("tcp: PING") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send(makeCommand({"PING"}));
    const auto v = cl.readReply();
    CHECK(v.has_value());
    CHECK_EQ(*v, std::string("PONG"));
}

TEST_CASE("tcp: SET and GET") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send(makeCommand({"SET", "k", "v"}));
    CHECK_EQ(*cl.readReply(), std::string("OK"));
    cl.send(makeCommand({"GET", "k"}));
    CHECK_EQ(*cl.readReply(), std::string("v"));
}

TEST_CASE("tcp: GET of a value containing CRLF and NUL is binary-safe") {
    ServerFixture fx;
    Client cl(fx.server.port());
    std::string binary;
    binary += "a";
    binary += "\r";
    binary += "\n";
    binary += '\0';
    binary += "z";
    cl.send(makeCommand({"SET", "b", binary}));
    CHECK_EQ(*cl.readReply(), std::string("OK"));
    cl.send(makeCommand({"GET", "b"}));
    const auto v = cl.readReply();
    CHECK(v.has_value());
    CHECK_EQ(v->size(), std::size_t{5});
    CHECK_EQ(*v, binary);
}

TEST_CASE("tcp: command split across two sends") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send(makeCommand({"SET", "k", "v"}));
    CHECK_EQ(*cl.readReply(), std::string("OK"));
    cl.send("*2\r\n$3\r\nGET\r\n");  // first half
    cl.send("$1\r\nk\r\n");          // second half
    const auto v = cl.readReply();
    CHECK(v.has_value());
    CHECK_EQ(*v, std::string("v"));
}

TEST_CASE("tcp: SET then GET across split sends with two replies") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send("*3\r\n$3\r\nSET\r\n$2\r\nkk\r\n$");
    cl.send("3\r\nvvv\r\n*2\r\n$3\r\nGET\r\n$2\r\nkk\r\n");
    CHECK_EQ(*cl.readReply(), std::string("OK"));
    CHECK_EQ(*cl.readReply(), std::string("vvv"));
}

TEST_CASE("tcp: two commands in one send produce two replies") {
    ServerFixture fx;
    Client cl(fx.server.port());
    const std::string two = makeCommand({"PING"}) + makeCommand({"PING"});
    cl.send(two);
    CHECK_EQ(*cl.readReply(), std::string("PONG"));
    CHECK_EQ(*cl.readReply(), std::string("PONG"));
}

TEST_CASE("tcp: malformed command gets an error reply, then the connection closes") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send(makeCommand({"PING"}));
    CHECK_EQ(*cl.readReply(), std::string("PONG"));
    cl.send("*abc\r\n");
    const auto err = cl.readReply();
    CHECK(err.has_value());
    CHECK_EQ(err->substr(0, 4), std::string("ERR "));
    CHECK(cl.closedByServer());
}

TEST_CASE("tcp: client disconnecting mid-command is dropped cleanly") {
    ServerFixture fx;
    {
        Client cl(fx.server.port());
        cl.send("*2\r\n$3\r\nGET\r\n");  // half a command
    }  // closes the socket mid-command
    // server must survive and serve a new client
    Client cl2(fx.server.port());
    cl2.send(makeCommand({"PING"}));
    CHECK_EQ(*cl2.readReply(), std::string("PONG"));
}

TEST_CASE("tcp: clean stop returns promptly even with a connected idle client") {
    ServerFixture fx;
    Client cl(fx.server.port());  // connected, sends nothing
    fx.server.stop();
    fx.runner.join();  // must not hang
    CHECK(true);
}

TEST_CASE("tcp: server purges expired keys in the serve loop") {
    FakeClock clock;
    KVStore store(KVStore::kUnlimited, clock.fn());
    TcpServer server(store, "127.0.0.1", 0);
    server.setPurgeInterval(std::chrono::milliseconds{0});
    std::string error;
    CHECK(server.start(error));
    std::thread runner([&server] { server.run(); });

    {
        Client cl(server.port());
        cl.send(makeCommand({"SET", "gone", "x"}));
        CHECK_EQ(*cl.readReply(), std::string("OK"));
        cl.send(makeCommand({"EXPIRE", "gone", "1"}));
        CHECK_EQ(*cl.readReply(), std::string("1"));
        clock.advance(std::chrono::seconds{2});
        cl.send(makeCommand({"PING"}));  // drives the serve loop
        CHECK_EQ(*cl.readReply(), std::string("PONG"));
    }

    server.stop();
    runner.join();
    CHECK_EQ(store.size(), std::size_t{0});  // purged, not just lazily skipped
}

TEST_CASE("tcp: PING with argument returns it as a bulk string") {
    ServerFixture fx;
    Client cl(fx.server.port());
    cl.send(makeCommand({"PING", "hello"}));
    CHECK_EQ(*cl.readReply(), std::string("hello"));
}
