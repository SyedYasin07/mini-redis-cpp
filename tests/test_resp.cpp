#include "test_framework.hpp"

#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"
#include "miniredis/resp.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace miniredis;

namespace {

void feedAll(RespParser& p, const std::string& data) {
    // byte-by-byte split: every boundary is a valid split point
    for (std::size_t i = 0; i < data.size(); ++i) {
        p.feed(std::string_view(data).substr(i, 1));
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Serializer
// ---------------------------------------------------------------------------

TEST_CASE("resp: serialize simple string, error, integer, bulk, null bulk") {
    CHECK_EQ(RespValue::simple("OK").serialize(), std::string("+OK\r\n"));
    CHECK_EQ(RespValue::error("ERR unknown").serialize(), std::string("-ERR unknown\r\n"));
    CHECK_EQ(RespValue::integer(7).serialize(), std::string(":7\r\n"));
    CHECK_EQ(RespValue::integer(-42).serialize(), std::string(":-42\r\n"));
    CHECK_EQ(RespValue::bulk("hello").serialize(), std::string("$5\r\nhello\r\n"));
    CHECK_EQ(RespValue::bulk("").serialize(), std::string("$0\r\n\r\n"));
    CHECK_EQ(RespValue::nullBulk().serialize(), std::string("$-1\r\n"));
}

TEST_CASE("resp: serialize bulk with binary payload") {
    std::string binary;
    binary.push_back('x');
    binary.push_back('\r');
    binary.push_back('\n');
    binary.push_back('\0');
    binary.push_back('y');
    const std::string wire = "$5\r\n" + binary + "\r\n";
    CHECK_EQ(RespValue::bulk(binary).serialize(), wire);
}

TEST_CASE("resp: serialize empty array, nested array, array of mixed types") {
    CHECK_EQ(RespValue::array({}).serialize(), std::string("*0\r\n"));

    const auto nested = RespValue::array({
        RespValue::simple("A"),
        RespValue::array({
            RespValue::bulk("b"),
            RespValue::nullBulk(),
            RespValue::integer(3),
        }),
        RespValue::error("E"),
    });
    CHECK_EQ(nested.serialize(),
             std::string("*3\r\n+A\r\n*3\r\n$1\r\nb\r\n$-1\r\n:3\r\n-E\r\n"));
}

// ---------------------------------------------------------------------------
// Parser: happy paths
// ---------------------------------------------------------------------------

TEST_CASE("resp: full command in one buffer") {
    RespParser p;
    p.feed("*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\n1\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"SET", "a", "1"}));
    CHECK_EQ(p.buffered(), std::size_t{0});
}

TEST_CASE("resp: command split at every single byte boundary") {
    const std::string data = "*2\r\n$3\r\nGET\r\n$2\r\nk1\r\n";
    for (std::size_t split = 0; split < data.size(); ++split) {
        RespParser p;
        p.feed(std::string_view(data).substr(0, split));
        auto r = p.next();
        if (split < data.size()) {
            CHECK(r.status == RespParser::Status::NeedMore);
        }
        p.feed(std::string_view(data).substr(split));
        r = p.next();
        CHECK(r.status == RespParser::Status::Complete);
        CHECK(r.args == (std::vector<std::string>{"GET", "k1"}));
    }
}

TEST_CASE("resp: two commands in one buffer") {
    RespParser p;
    p.feed("*1\r\n$4\r\nPING\r\n*1\r\n$4\r\nPING\r\n");
    auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"PING"}));
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"PING"}));
    r = p.next();
    CHECK(r.status == RespParser::Status::NeedMore);
}

TEST_CASE("resp: empty array is a complete (empty) command") {
    RespParser p;
    p.feed("*0\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args.empty());
}

TEST_CASE("resp: empty and null bulk strings") {
    RespParser p;
    p.feed("*3\r\n$0\r\n\r\n$-1\r\n$2\r\nhi\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"", "", "hi"}));
}

TEST_CASE("resp: binary-safe bulk argument") {
    std::string binary;
    binary += "a";
    binary += "\r";
    binary += "\n";
    binary += '\0';
    binary += "z";
    RespParser p;
    p.feed("*2\r\n$3\r\nSET\r\n$5\r\n" + binary + "\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK_EQ(r.args.size(), std::size_t{2});
    CHECK_EQ(r.args[0], std::string("SET"));
    CHECK_EQ(r.args[1].size(), std::size_t{5});
    CHECK_EQ(r.args[1], binary);
}

TEST_CASE("resp: partial data, then rest arrives") {
    RespParser p;
    p.feed("*2\r\n$3\r\nGET\r\n$1");  // second element truncated mid-length-line
    auto r = p.next();
    CHECK(r.status == RespParser::Status::NeedMore);
    p.feed("\r\nk\r\n");
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"GET", "k"}));
    CHECK_EQ(p.buffered(), std::size_t{0});  // nothing duplicated or lost
}

TEST_CASE("resp: byte-by-byte feeding of a full command") {
    RespParser p;
    feedAll(p, "*3\r\n$3\r\nSET\r\n$2\r\nkk\r\n$3\r\nvvv\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"SET", "kk", "vvv"}));
}

TEST_CASE("resp: bulk terminator arriving in pieces") {
    RespParser p;
    p.feed("*1\r\n$5\r\nhello\r");
    auto r = p.next();
    CHECK(r.status == RespParser::Status::NeedMore);
    p.feed("\n");
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"hello"}));
}

// ---------------------------------------------------------------------------
// Parser: malformed input
// ---------------------------------------------------------------------------

TEST_CASE("resp: bad prefix is rejected") {
    const std::string_view bad[] = {"+OK\r\n", ":5\r\n", "$5\r\nhello\r\n", "garbage\r\n", "\r\n"};
    for (const std::string_view b : bad) {
        RespParser p;
        p.feed(b);
        const auto r = p.next();
        CHECK(r.status == RespParser::Status::Error);
        CHECK(!r.error.empty());
    }
}

TEST_CASE("resp: non-numeric array length") {
    RespParser p;
    p.feed("*abc\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("length") != std::string::npos);
}

TEST_CASE("resp: non-numeric bulk length") {
    RespParser p;
    p.feed("*1\r\n$three\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("length") != std::string::npos);
}

TEST_CASE("resp: numeric overflow in array length") {
    RespParser p;
    p.feed("*99999999999999999999\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("overflow") != std::string::npos);
}

TEST_CASE("resp: numeric overflow in bulk length") {
    RespParser p;
    p.feed("*1\r\n$99999999999999999999\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("overflow") != std::string::npos);
}

TEST_CASE("resp: negative array length") {
    RespParser p;
    p.feed("*-2\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("negative") != std::string::npos);
}

TEST_CASE("resp: bulk length below -1") {
    RespParser p;
    p.feed("*1\r\n$-2\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("bulk length") != std::string::npos);
}

TEST_CASE("resp: missing CRLF after bulk data") {
    RespParser p;
    p.feed("*1\r\n$5\r\nhelloXY");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("CRLF") != std::string::npos);
}

TEST_CASE("resp: wrong CRLF after bulk data") {
    RespParser p;
    p.feed("*1\r\n$5\r\nhello\rX");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("CRLF") != std::string::npos);
}

TEST_CASE("resp: element with wrong prefix") {
    RespParser p;
    p.feed("*1\r\n:5\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
}

TEST_CASE("resp: trailing garbage after a valid command is an error later") {
    RespParser p;
    p.feed("*1\r\n$2\r\nok\r\n");
    p.feed("\xFF\xFE" "bad\r\n");  // complete line with a bad prefix
    auto r = p.next();  // first command still parses from intact bytes
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"ok"}));
    r = p.next();
    CHECK(r.status == RespParser::Status::Error);
}

TEST_CASE("resp: error latches, reset clears, parser survives garbage") {
    RespParser p;
    p.feed("*abc\r\n");
    auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    r = p.next();  // sticky
    CHECK(r.status == RespParser::Status::Error);
    p.feed("more junk");
    r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(!r.error.empty());

    p.reset();
    CHECK(!p.hasError());
    p.feed("*1\r\n$4\r\nPING\r\n");
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK(r.args == (std::vector<std::string>{"PING"}));
}

// ---------------------------------------------------------------------------
// Parser: limits
// ---------------------------------------------------------------------------

TEST_CASE("resp: max args limit") {
    RespParser::Limits lim;
    lim.maxArgs = 2;
    RespParser p(lim);
    p.feed("*3\r\n$1\r\na\r\n$1\r\nb\r\n$1\r\nc\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("arguments") != std::string::npos);

    RespParser ok(lim);
    ok.feed("*2\r\n$1\r\na\r\n$1\r\nb\r\n");
    CHECK(ok.next().status == RespParser::Status::Complete);
}

TEST_CASE("resp: max bulk length limit") {
    RespParser::Limits lim;
    lim.maxBulkLength = 4;
    RespParser p(lim);
    p.feed("*1\r\n$5\r\nhello\r\n");
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("too long") != std::string::npos);

    RespParser ok(lim);
    ok.feed("*1\r\n$4\r\nhell\r\n");
    CHECK(ok.next().status == RespParser::Status::Complete);
}

TEST_CASE("resp: max buffer limit") {
    RespParser::Limits lim;
    lim.maxBuffer = 8;
    RespParser p(lim);
    p.feed("*1\r\n$4\r\nhe");  // 9 unparsed bytes > 8
    const auto r = p.next();
    CHECK(r.status == RespParser::Status::Error);
    CHECK(r.error.find("buffer") != std::string::npos);

    // exactly 8 unparsed bytes (incomplete command) is still fine
    RespParser ok(lim);
    ok.feed("*1\r\n$4\r\n");  // 8 bytes, header + bulk header, no data yet
    CHECK_EQ(ok.buffered(), std::size_t{8});
    CHECK(ok.next().status == RespParser::Status::NeedMore);
}

TEST_CASE("resp: max buffer does not trigger after consuming commands") {
    RespParser::Limits lim;
    lim.maxBuffer = 16;
    RespParser p(lim);
    p.feed("*1\r\n$1\r\na\r\n");
    CHECK(p.next().status == RespParser::Status::Complete);
    p.feed("*1\r\n$1\r\nb\r\n");
    CHECK(p.next().status == RespParser::Status::Complete);
}

// ---------------------------------------------------------------------------
// Dispatcher bridge
// ---------------------------------------------------------------------------

TEST_CASE("resp: executeCommand maps dispatcher replies to RespValues") {
    KVStore store;
    CommandDispatcher disp(store);

    // PING -> simple string PONG
    auto v = executeCommand(disp, {"PING"});
    CHECK(std::holds_alternative<SimpleString>(v.raw()));
    CHECK_EQ(v.serialize(), std::string("+PONG\r\n"));

    // SET -> simple OK
    v = executeCommand(disp, {"SET", "k", "v"});
    CHECK_EQ(v.serialize(), std::string("+OK\r\n"));

    // GET hit -> bulk string (binary-safe, CRLF allowed inside)
    v = executeCommand(disp, {"GET", "k"});
    CHECK(std::holds_alternative<BulkString>(v.raw()));
    CHECK_EQ(v.serialize(), std::string("$1\r\nv\r\n"));

    // GET miss -> null bulk
    v = executeCommand(disp, {"GET", "missing"});
    CHECK(std::holds_alternative<NullBulk>(v.raw()));
    CHECK_EQ(v.serialize(), std::string("$-1\r\n"));

    // INCRBY -> integer
    v = executeCommand(disp, {"INCRBY", "ctr", "5"});
    CHECK(std::holds_alternative<std::int64_t>(v.raw()));
    CHECK_EQ(v.serialize(), std::string(":5\r\n"));

    // DEL -> integer count
    v = executeCommand(disp, {"DEL", "k"});
    CHECK_EQ(v.serialize(), std::string(":1\r\n"));

    // unknown command -> error
    v = executeCommand(disp, {"NOSUCH", "x"});
    CHECK(std::holds_alternative<RespError>(v.raw()));
    CHECK(v.serialize().find("unknown command") != std::string::npos);
    CHECK_EQ(v.serialize().substr(0, 1), std::string("-"));

    // wrong arity -> error
    v = executeCommand(disp, {"SET"});
    CHECK(std::holds_alternative<RespError>(v.raw()));
}

TEST_CASE("resp: end-to-end wire bytes -> parser -> execute -> wire bytes") {
    KVStore store;
    CommandDispatcher disp(store);
    RespParser p;

    p.feed("*3\r\n$3\r\nSET\r\n$4\r\nname\r\n$5\r\nYasin\r\n");
    auto r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK_EQ(executeCommand(disp, r.args).serialize(), std::string("+OK\r\n"));

    p.feed("*2\r\n$3\r\nGET\r\n$4\r\nname\r\n");
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK_EQ(executeCommand(disp, r.args).serialize(), std::string("$5\r\nYasin\r\n"));

    // empty bulk argument (SET with empty key)
    p.feed("*3\r\n$3\r\nSET\r\n$0\r\n\r\n$1\r\nx\r\n");
    r = p.next();
    CHECK(r.status == RespParser::Status::Complete);
    CHECK_EQ(r.args[1], std::string(""));
    const auto reply = executeCommand(disp, r.args);
    CHECK_EQ(reply.serialize(), std::string("+OK\r\n"));
}
