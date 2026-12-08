#include "miniredis/resp.hpp"

#include "miniredis/command_dispatcher.hpp"

#include <charconv>
#include <limits>
#include <utility>

namespace miniredis {

// ---------------------------------------------------------------------------
// RespValue
// ---------------------------------------------------------------------------

RespValue RespValue::simple(std::string value) {
    return RespValue(SimpleString{std::move(value)});
}

RespValue RespValue::error(std::string message) {
    return RespValue(RespError{std::move(message)});
}

RespValue RespValue::integer(std::int64_t value) {
    return RespValue(value);
}

RespValue RespValue::bulk(std::string value) {
    return RespValue(BulkString{std::move(value)});
}

RespValue RespValue::nullBulk() {
    return RespValue(NullBulk{});
}

RespValue RespValue::array(std::vector<RespValue> items) {
    return RespValue(RespArray{std::move(items)});
}

std::string RespValue::serialize() const {
    struct Visitor {
        std::string operator()(const SimpleString& s) const {
            return "+" + s.value + "\r\n";
        }
        std::string operator()(const RespError& e) const {
            return "-" + e.message + "\r\n";
        }
        std::string operator()(std::int64_t n) const {
            return ":" + std::to_string(n) + "\r\n";
        }
        std::string operator()(const BulkString& b) const {
            return "$" + std::to_string(b.value.size()) + "\r\n" + b.value + "\r\n";
        }
        std::string operator()(const NullBulk&) const {
            return "$-1\r\n";
        }
        std::string operator()(const RespArray& a) const {
            std::string out = "*" + std::to_string(a.items.size()) + "\r\n";
            for (const auto& item : a.items) {
                out += item.serialize();
            }
            return out;
        }
    };
    return std::visit(Visitor{}, v_);
}

// ---------------------------------------------------------------------------
// RespParser
// ---------------------------------------------------------------------------

void RespParser::feed(std::string_view data) {
    if (hasError()) {
        return;  // latched; further input is ignored until reset()
    }
    buffer_.append(data.data(), data.size());
    if (buffer_.size() - pos_ > limits_.maxBuffer) {
        fail("protocol error: unparsed buffer exceeds " +
             std::to_string(limits_.maxBuffer) + " bytes");
    }
}

void RespParser::reset() {
    buffer_.clear();
    pos_ = 0;
    error_.clear();
}

void RespParser::fail(std::string message) {
    if (!hasError()) {
        error_ = std::move(message);
    }
}

std::size_t RespParser::findLineEnd(std::size_t pos) const {
    return buffer_.find("\r\n", pos);
}

bool RespParser::parseLengthLine(std::size_t lineStart, std::size_t lineEnd,
                                 char expectedPrefix, std::int64_t& out,
                                 std::string& err) const {
    if (lineStart >= buffer_.size() || buffer_[lineStart] != expectedPrefix) {
        err = std::string("protocol error: expected '") + expectedPrefix + "' prefix";
        return false;
    }
    const char* begin = buffer_.data() + lineStart + 1;
    const char* end = buffer_.data() + lineEnd;
    if (begin == end) {
        err = "protocol error: empty length line";
        return false;
    }
    // std::from_chars rejects leading '+', spaces, and base prefixes; it also
    // reports overflow via result.ec instead of wrapping around.
    auto [ptr, ec] = std::from_chars(begin, end, out);
    if (ec == std::errc::result_out_of_range) {
        err = "protocol error: length overflow";
        return false;
    }
    if (ec != std::errc{} || ptr != end) {
        err = "protocol error: invalid length";
        return false;
    }
    return true;
}

RespParser::Result RespParser::next() {
    Result result;

    if (hasError()) {
        result.status = Status::Error;
        result.error = error_;
        return result;
    }

    // Compact consumed bytes out of the buffer before parsing.
    if (pos_ > 0) {
        buffer_.erase(0, pos_);
        pos_ = 0;
    }

    // ---- Array header: "*<n>\r\n" --------------------------------------
    const std::size_t arrayLineEnd = findLineEnd(0);
    if (arrayLineEnd == std::string::npos) {
        result.status = Status::NeedMore;
        return result;
    }

    std::int64_t argCount = 0;
    std::string err;
    if (!parseLengthLine(0, arrayLineEnd, '*', argCount, err)) {
        fail(std::move(err));
        result.status = Status::Error;
        result.error = error_;
        return result;
    }
    if (argCount < 0) {
        fail("protocol error: invalid multibulk length (negative array header)");
        result.status = Status::Error;
        result.error = error_;
        return result;
    }
    if (static_cast<std::uint64_t>(argCount) > limits_.maxArgs) {
        fail("protocol error: too many arguments (limit " +
             std::to_string(limits_.maxArgs) + ")");
        result.status = Status::Error;
        result.error = error_;
        return result;
    }

    std::size_t pos = arrayLineEnd + 2;  // skip header CRLF

    // ---- Elements: each "$<len>\r\n<bytes>\r\n" -------------------------
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argCount));

    for (std::int64_t i = 0; i < argCount; ++i) {
        const std::size_t bulkLineEnd = findLineEnd(pos);
        if (bulkLineEnd == std::string::npos) {
            result.status = Status::NeedMore;
            return result;  // parsed bytes stay buffered; nothing consumed
        }

        std::int64_t bulkLen = 0;
        if (!parseLengthLine(pos, bulkLineEnd, '$', bulkLen, err)) {
            fail(std::move(err));
            result.status = Status::Error;
            result.error = error_;
            return result;
        }

        if (bulkLen == -1) {
            // Null bulk: Redis servers reject null arguments in commands, but
            // we accept them as empty arguments.
            args.emplace_back();
            pos = bulkLineEnd + 2;
            continue;
        }
        if (bulkLen < -1) {
            fail("protocol error: invalid bulk length");
            result.status = Status::Error;
            result.error = error_;
            return result;
        }
        const auto len = static_cast<std::uint64_t>(bulkLen);
        if (len > limits_.maxBulkLength) {
            fail("protocol error: bulk string too long (limit " +
                 std::to_string(limits_.maxBulkLength) + ")");
            result.status = Status::Error;
            result.error = error_;
            return result;
        }

        const std::size_t dataStart = bulkLineEnd + 2;
        const std::size_t dataEnd = dataStart + static_cast<std::size_t>(len);
        // Guard against dataEnd wrapping before touching the buffer.
        if (dataEnd < dataStart || dataEnd + 2 > buffer_.size()) {
            result.status = Status::NeedMore;
            return result;
        }
        if (buffer_[dataEnd] != '\r' || buffer_[dataEnd + 1] != '\n') {
            fail("protocol error: expected CRLF after bulk data");
            result.status = Status::Error;
            result.error = error_;
            return result;
        }

        args.emplace_back(buffer_, dataStart, static_cast<std::size_t>(len));
        pos = dataEnd + 2;
    }

    // All elements present: consume exactly this command, keep leftovers.
    pos_ = pos;
    result.status = Status::Complete;
    result.args = std::move(args);
    return result;
}

// ---------------------------------------------------------------------------
// Dispatcher bridge
// ---------------------------------------------------------------------------

RespValue executeCommand(CommandDispatcher& dispatcher, const std::vector<std::string>& args) {
    const std::string reply = dispatcher.execute(args);

    static constexpr std::string_view kError = "(error) ";
    static constexpr std::string_view kInteger = "(integer) ";
    static constexpr std::string_view kNil = "(nil)";

    if (args.empty()) {
        return RespValue::nullBulk();
    }
    if (reply.rfind(kError, 0) == 0) {
        return RespValue::error(reply.substr(kError.size()));
    }
    if (reply == kNil) {
        return RespValue::nullBulk();
    }
    if (reply.rfind(kInteger, 0) == 0) {
        std::int64_t n = 0;
        const char* begin = reply.data() + kInteger.size();
        const char* end = reply.data() + reply.size();
        const auto [ptr, ec] = std::from_chars(begin, end, n);
        if (ec == std::errc{} && ptr == end) {
            return RespValue::integer(n);
        }
    }
    return RespValue::simple(reply);
}

}  // namespace miniredis
