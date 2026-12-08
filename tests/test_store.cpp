#include "test_framework.hpp"

#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"

#include <limits>
#include <string>
#include <vector>

using miniredis::CommandDispatcher;
using miniredis::KVStore;

TEST_CASE("KVStore SET, GET, overwrite and missing") {
    KVStore store;
    CHECK(!store.get("missing").has_value());

    store.set("name", "alice");
    CHECK_EQ(store.get("name").value(), std::string("alice"));

    store.set("name", "bob");
    CHECK_EQ(store.get("name").value(), std::string("bob"));
    CHECK_EQ(store.size(), std::size_t{1});
}

TEST_CASE("KVStore DEL and EXISTS") {
    KVStore store;
    store.set("a", "1");
    store.set("b", "2");

    CHECK_EQ(store.exists({"a", "b", "c", "a"}), std::size_t{3});
    CHECK_EQ(store.del({"a", "c"}), std::size_t{1});
    CHECK(!store.get("a").has_value());
    CHECK_EQ(store.exists({"a", "b"}), std::size_t{1});
}

TEST_CASE("KVStore INCRBY normal and overflow cases") {
    KVStore store;
    std::string err;

    auto v1 = store.incrBy("counter", 5, err);
    CHECK(v1.has_value());
    CHECK_EQ(*v1, std::int64_t{5});

    auto v2 = store.incrBy("counter", -2, err);
    CHECK(v2.has_value());
    CHECK_EQ(*v2, std::int64_t{3});

    store.set("bad", "abc");
    CHECK(!store.incrBy("bad", 1, err).has_value());
    CHECK(!err.empty());

    store.set("max", std::to_string(std::numeric_limits<std::int64_t>::max()));
    err.clear();
    CHECK(!store.incrBy("max", 1, err).has_value());
    CHECK(!err.empty());

    store.set("min", std::to_string(std::numeric_limits<std::int64_t>::min()));
    err.clear();
    CHECK(!store.incrBy("min", -1, err).has_value());
    CHECK(!err.empty());
}

TEST_CASE("KVStore DECRBY normal, negative delta, and overflow cases") {
    KVStore store;
    std::string err;

    auto v1 = store.decrBy("counter", 4, err);
    CHECK(v1.has_value());
    CHECK_EQ(*v1, std::int64_t{-4});

    auto v2 = store.decrBy("counter", -10, err);
    CHECK(v2.has_value());
    CHECK_EQ(*v2, std::int64_t{6});

    store.set("bad", "12x");
    CHECK(!store.decrBy("bad", 1, err).has_value());

    store.set("min", std::to_string(std::numeric_limits<std::int64_t>::min()));
    err.clear();
    CHECK(!store.decrBy("min", 1, err).has_value());
    CHECK(!err.empty());

    // Subtracting INT64_MIN from -10 would result in (-10 - INT64_MIN), which fits!
    // Subtracting INT64_MIN from 0 overflows INT64_MAX.
    store.set("zero", "0");
    err.clear();
    CHECK(!store.decrBy("zero", std::numeric_limits<std::int64_t>::min(), err).has_value());
    CHECK(!err.empty());
}

TEST_CASE("CommandDispatcher PING, SET, GET, DEL, EXISTS, INCRBY and errors") {
    KVStore store;
    CommandDispatcher dispatcher(store);

    CHECK_EQ(dispatcher.execute({"ping"}), std::string("PONG"));
    CHECK_EQ(dispatcher.execute({"PING", "hi"}), std::string("hi"));
    CHECK_EQ(dispatcher.execute({"set", "k", "10"}), std::string("OK"));
    CHECK_EQ(dispatcher.execute({"get", "k"}), std::string("10"));
    CHECK_EQ(dispatcher.execute({"exists", "k", "missing"}), std::string("(integer) 1"));
    CHECK_EQ(dispatcher.execute({"incrby", "k", "5"}), std::string("(integer) 15"));
    CHECK_EQ(dispatcher.execute({"del", "k"}), std::string("(integer) 1"));
    CHECK_EQ(dispatcher.execute({"get", "k"}), std::string("(nil)"));
    CHECK_EQ(dispatcher.execute({"unknown"}).rfind("(error)", 0), std::size_t{0});
}

TEST_CASE("REPL tokenizeLine handles whitespace and quotes") {
    std::vector<std::string> tokens;
    std::string err;

    CHECK(miniredis::tokenizeLine("  SET   greeting  \"hello world\"  ", tokens, err));
    CHECK_EQ(tokens.size(), std::size_t{3});
    CHECK_EQ(tokens[0], std::string("SET"));
    CHECK_EQ(tokens[1], std::string("greeting"));
    CHECK_EQ(tokens[2], std::string("hello world"));

    CHECK(!miniredis::tokenizeLine("SET k \"unclosed", tokens, err));
    CHECK(!err.empty());
}
