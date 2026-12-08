#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace miniredis {

class CommandDispatcher;

// ---------------------------------------------------------------------------
// RESP2 value (https://redis.io/docs/latest/develop/reference/protocol-spec/)
// ---------------------------------------------------------------------------

struct SimpleString {
    std::string value;  // must not contain CR/LF
};

struct RespError {
    std::string message;
};

struct BulkString {
    std::string value;  // binary-safe, may contain CR/LF/NUL
};

struct NullBulk {};

class RespValue;

// std::vector with an incomplete element type is legal since C++17, so this
// recursive value type works without indirection.
struct RespArray {
    std::vector<RespValue> items;
};

class RespValue {
public:
    using Variant = std::variant<SimpleString, RespError, std::int64_t, BulkString, NullBulk, RespArray>;

    RespValue() : v_(NullBulk{}) {}

    static RespValue simple(std::string value);
    static RespValue error(std::string message);
    static RespValue integer(std::int64_t value);
    static RespValue bulk(std::string value);
    static RespValue nullBulk();
    static RespValue array(std::vector<RespValue> items);

    // Exact RESP2 wire bytes for this value.
    std::string serialize() const;

    const Variant& raw() const { return v_; }

private:
    explicit RespValue(Variant v) : v_(std::move(v)) {}

    Variant v_;
};

// ---------------------------------------------------------------------------
// Incremental RESP2 parser (server side: expects arrays of bulk strings).
// ---------------------------------------------------------------------------

class RespParser {
public:
    struct Limits {
        std::size_t maxArgs = 1024;
        std::size_t maxBulkLength = 512 * 1024;  // 512 KiB per argument
        std::size_t maxBuffer = 16 * 1024 * 1024;  // 16 MiB unparsed bytes
    };

    enum class Status { NeedMore, Complete, Error };

    struct Result {
        Status status = Status::NeedMore;
        std::vector<std::string> args;  // valid when status == Complete
        std::string error;              // valid when status == Error
    };

    RespParser() : limits_(Limits{}) {}
    explicit RespParser(Limits limits) : limits_(limits) {}

    // Appends raw bytes to the internal buffer. Never throws on bad input;
    // limits are reported through next() as errors.
    void feed(std::string_view data);

    // Attempts to parse one complete command (array of bulk strings) from the
    // buffer. On Complete the consumed bytes are removed and any leftover is
    // kept for the next call. On Error the parser latches the error until
    // reset(); it never reads past the end of the buffer.
    Result next();

    bool hasError() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

    // Bytes buffered but not yet consumed (useful in tests).
    std::size_t buffered() const { return buffer_.size() - pos_; }

    // Drops everything and clears a latched error.
    void reset();

private:
    // Parsing helpers, all operating on buffer_[pos_..].
    std::size_t findLineEnd(std::size_t pos) const;  // npos if no CRLF
    bool parseLengthLine(std::size_t lineStart, std::size_t lineEnd,
                         char expectedPrefix, std::int64_t& out, std::string& err) const;
    void fail(std::string message);

    Limits limits_;
    std::string buffer_;
    std::size_t pos_ = 0;  // start of unparsed data in buffer_
    std::string error_;
};

// ---------------------------------------------------------------------------
// Bridge to the existing dispatcher
// ---------------------------------------------------------------------------

// Executes a parsed command and converts the dispatcher's printable reply
// into a typed RespValue:
//   "(error) ..."  -> RespError
//   "(nil)"        -> null bulk
//   "(integer) N"  -> integer
//   anything else  -> simple string (OK, PONG, stored values)
RespValue executeCommand(CommandDispatcher& dispatcher, const std::vector<std::string>& args);

}  // namespace miniredis
