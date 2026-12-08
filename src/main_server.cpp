#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"
#include "miniredis/tcp_server.hpp"

#include <csignal>
#include <iostream>
#include <string>

namespace {

void onInterrupt(int) {
    // Only an atomic store; safe enough for Windows console handlers.
    miniredis::TcpServer::requestGlobalStop();
}

}  // namespace

int main(int argc, char** argv) {
    unsigned short port = 6380;
    if (argc > 1) {
        try {
            const long parsed = std::stol(argv[1]);
            if (parsed < 0 || parsed > 65535) {
                throw std::out_of_range("port");
            }
            port = static_cast<unsigned short>(parsed);
        } catch (const std::exception&) {
            std::cerr << "usage: miniredis_server [port 0-65535]\n";
            return 1;
        }
    }

    std::signal(SIGINT, onInterrupt);
    std::signal(SIGTERM, onInterrupt);

    miniredis::KVStore store;
    miniredis::TcpServer server(store, "127.0.0.1", port);

    std::string error;
    if (!server.start(error)) {
        std::cerr << "failed to start server: " << error << "\n";
        return 1;
    }

    std::cout << "MiniRedis listening on 127.0.0.1:" << server.port()
              << " (Ctrl+C to stop)\n" << std::flush;

    server.run();
    std::cout << "server stopped\n";
    return 0;
}
