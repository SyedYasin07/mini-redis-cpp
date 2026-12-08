#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"

#include <iostream>
#include <string>
#include <vector>

int main() {
    miniredis::KVStore store;
    miniredis::CommandDispatcher dispatcher(store);

    std::cout << "MiniRedis REPL (Phase 2). Type 'quit' or 'exit' to stop.\n";
    std::string line;

    while (true) {
        std::cout << "miniredis> " << std::flush;
        if (!std::getline(std::cin, line)) {
            break;
        }

        std::vector<std::string> tokens;
        std::string parseError;
        if (!miniredis::tokenizeLine(line, tokens, parseError)) {
            std::cout << "(error) " << parseError << '\n';
            continue;
        }
        if (tokens.empty()) {
            continue;
        }
        if (tokens[0] == "quit" || tokens[0] == "exit" ||
            tokens[0] == "QUIT" || tokens[0] == "EXIT") {
            break;
        }

        std::cout << dispatcher.execute(tokens) << '\n';
    }

    return 0;
}
