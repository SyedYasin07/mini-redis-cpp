#include "miniredis/command_dispatcher.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <utility>

namespace miniredis {
namespace {

std::string toUpperAscii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return out;
}

bool parseDelta(std::string_view sv, std::int64_t& out) {
    if (sv.empty()) {
        return false;
    }
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    auto [ptr, ec] = std::from_chars(begin, end, out);
    return ec == std::errc{} && ptr == end;
}

std::string wrongArity(const std::string& cmd) {
    return "(error) ERR wrong number of arguments for '" + cmd + "' command";
}

}  // namespace

std::string CommandDispatcher::execute(const std::vector<std::string>& args) {
    if (args.empty()) {
        return "";
    }

    const std::string cmd = toUpperAscii(args[0]);

    if (cmd == "PING") {
        if (args.size() == 1) {
            return "PONG";
        }
        if (args.size() == 2) {
            return args[1];
        }
        return wrongArity(cmd);
    }

    if (cmd == "SET") {
        if (args.size() != 3) {
            return wrongArity(cmd);
        }
        store_.set(args[1], args[2]);
        return "OK";
    }

    if (cmd == "GET") {
        if (args.size() != 2) {
            return wrongArity(cmd);
        }
        auto value = store_.get(args[1]);
        return value.has_value() ? *value : "(nil)";
    }

    if (cmd == "DEL") {
        if (args.size() < 2) {
            return wrongArity(cmd);
        }
        std::vector<std::string> keys(args.begin() + 1, args.end());
        return "(integer) " + std::to_string(store_.del(keys));
    }

    if (cmd == "EXISTS") {
        if (args.size() < 2) {
            return wrongArity(cmd);
        }
        std::vector<std::string> keys(args.begin() + 1, args.end());
        return "(integer) " + std::to_string(store_.exists(keys));
    }

    if (cmd == "INCRBY" || cmd == "DECRBY") {
        if (args.size() != 3) {
            return wrongArity(cmd);
        }
        std::int64_t delta = 0;
        if (!parseDelta(args[2], delta)) {
            return "(error) ERR value is not an integer or out of range";
        }
        std::string error;
        auto result = (cmd == "INCRBY")
            ? store_.incrBy(args[1], delta, error)
            : store_.decrBy(args[1], delta, error);
        if (!result.has_value()) {
            return "(error) " + error;
        }
        return "(integer) " + std::to_string(*result);
    }

    if (cmd == "EXPIRE") {
        if (args.size() != 3) {
            return wrongArity(cmd);
        }
        std::int64_t seconds = 0;
        if (!parseDelta(args[2], seconds)) {
            return "(error) ERR value is not an integer or out of range";
        }
        return store_.expire(args[1], seconds) ? "(integer) 1" : "(integer) 0";
    }

    if (cmd == "TTL") {
        if (args.size() != 2) {
            return wrongArity(cmd);
        }
        return "(integer) " + std::to_string(store_.ttl(args[1]));
    }

    return "(error) ERR unknown command '" + args[0] + "'";
}

bool tokenizeLine(std::string_view line, std::vector<std::string>& outTokens, std::string& error) {
    outTokens.clear();
    std::string current;
    bool inToken = false;
    bool inQuotes = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (inQuotes) {
            if (ch == '"') {
                inQuotes = false;
            } else {
                current.push_back(ch);
            }
            continue;
        }

        if (std::isspace(static_cast<unsigned char>(ch))) {
            if (inToken) {
                outTokens.push_back(std::move(current));
                current.clear();
                inToken = false;
            }
        } else if (ch == '"') {
            inQuotes = true;
            inToken = true;
        } else {
            current.push_back(ch);
            inToken = true;
        }
    }

    if (inQuotes) {
        error = "ERR unclosed quote";
        return false;
    }
    if (inToken) {
        outTokens.push_back(std::move(current));
    }
    return true;
}

RespValue CommandDispatcher::executeTyped(const std::vector<std::string>& args) {
    if (args.empty()) {
        return RespValue::nullBulk();
    }

    const std::string cmd = toUpperAscii(args[0]);

    if (cmd == "PING") {
        if (args.size() == 1) {
            return RespValue::simple("PONG");
        }
        if (args.size() == 2) {
            return RespValue::bulk(args[1]);
        }
        return RespValue::error(wrongArity(cmd));
    }

    if (cmd == "SET") {
        if (args.size() != 3) {
            return RespValue::error(wrongArity(cmd));
        }
        store_.set(args[1], args[2]);
        return RespValue::simple("OK");
    }

    if (cmd == "GET") {
        if (args.size() != 2) {
            return RespValue::error(wrongArity(cmd));
        }
        auto value = store_.get(args[1]);
        return value.has_value() ? RespValue::bulk(std::move(*value))
                                 : RespValue::nullBulk();
    }

    if (cmd == "DEL") {
        if (args.size() < 2) {
            return RespValue::error(wrongArity(cmd));
        }
        std::vector<std::string> keys(args.begin() + 1, args.end());
        return RespValue::integer(static_cast<std::int64_t>(store_.del(keys)));
    }

    if (cmd == "EXISTS") {
        if (args.size() < 2) {
            return RespValue::error(wrongArity(cmd));
        }
        std::vector<std::string> keys(args.begin() + 1, args.end());
        return RespValue::integer(static_cast<std::int64_t>(store_.exists(keys)));
    }

    if (cmd == "INCRBY" || cmd == "DECRBY") {
        if (args.size() != 3) {
            return RespValue::error(wrongArity(cmd));
        }
        std::int64_t delta = 0;
        if (!parseDelta(args[2], delta)) {
            return RespValue::error("ERR value is not an integer or out of range");
        }
        std::string error;
        auto result = (cmd == "INCRBY")
            ? store_.incrBy(args[1], delta, error)
            : store_.decrBy(args[1], delta, error);
        if (!result.has_value()) {
            return RespValue::error(std::move(error));
        }
        return RespValue::integer(*result);
    }

    if (cmd == "EXPIRE") {
        if (args.size() != 3) {
            return RespValue::error(wrongArity(cmd));
        }
        std::int64_t seconds = 0;
        if (!parseDelta(args[2], seconds)) {
            return RespValue::error("ERR value is not an integer or out of range");
        }
        return RespValue::integer(store_.expire(args[1], seconds) ? 1 : 0);
    }

    if (cmd == "TTL") {
        if (args.size() != 2) {
            return RespValue::error(wrongArity(cmd));
        }
        return RespValue::integer(store_.ttl(args[1]));
    }

    return RespValue::error("ERR unknown command '" + args[0] + "'");
}

}  // namespace miniredis
