#pragma once

#include "miniredis/kv_store.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace miniredis {

// Simple command dispatcher for Phase 1 console REPL and tests.
class CommandDispatcher {
public:
    explicit CommandDispatcher(KVStore& store) : store_(store) {}

    // Executes a tokenized command (e.g., {"SET", "a", "1"}) and returns a printable reply.
    std::string execute(const std::vector<std::string>& args);

private:
    KVStore& store_;
};

// Splits a REPL input line into tokens, supporting simple double-quoted arguments.
// Sets error if quotes are unclosed.
bool tokenizeLine(std::string_view line, std::vector<std::string>& outTokens, std::string& error);

}  // namespace miniredis
