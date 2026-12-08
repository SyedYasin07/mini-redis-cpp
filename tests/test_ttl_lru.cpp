#include "test_framework.hpp"

#include "miniredis/command_dispatcher.hpp"
#include "miniredis/kv_store.hpp"

#include <chrono>
#include <limits>
#include <string>
#include <vector>

using miniredis::CommandDispatcher;
using miniredis::KVStore;
using namespace std::chrono_literals;

namespace {

struct FakeClock {
    KVStore::TimePoint now{KVStore::TimePoint{1000s}};

    KVStore::ClockFn fn() {
        return [this] { return now; };
    }

    void advance(KVStore::Clock::duration d) { now += d; }
};

}  // namespace

TEST_CASE("TTL missing, persistent, countdown, lazy expiry, SET clears TTL, EXPIRE <= 0") {
    FakeClock clock;
    KVStore store(KVStore::kUnlimited, clock.fn());

    CHECK_EQ(store.ttl("missing"), std::int64_t{-2});
    CHECK(!store.expire("missing", 10));

    store.set("session", "abc");
    CHECK_EQ(store.ttl("session"), std::int64_t{-1});

    CHECK(store.expire("session", 10));
    CHECK_EQ(store.ttl("session"), std::int64_t{10});

    clock.advance(4s);
    CHECK_EQ(store.ttl("session"), std::int64_t{6});
    CHECK_EQ(store.get("session").value(), std::string("abc"));

    // SET clears an existing TTL
    store.set("session", "xyz");
    CHECK_EQ(store.ttl("session"), std::int64_t{-1});

    // EXPIRE <= 0 deletes the key immediately
    CHECK(store.expire("session", 0));
    CHECK_EQ(store.ttl("session"), std::int64_t{-2});
    CHECK(!store.get("session").has_value());
    CHECK(store.debugCheckInvariants());

    // EXPIRE negative also deletes; missing key returns false
    store.set("temp", "1");
    CHECK(store.expire("temp", -5));
    CHECK_EQ(store.size(), std::size_t{0});
    CHECK(!store.expire("temp", -1));

    // Lazy expiry at exact deadline
    store.set("token", "v1");
    CHECK(store.expire("token", 5));
    clock.advance(5s);
    CHECK(!store.get("token").has_value());
    CHECK_EQ(store.ttl("token"), std::int64_t{-2});
    CHECK_EQ(store.size(), std::size_t{0});
    CHECK(store.debugCheckInvariants());
}

TEST_CASE("TTL huge EXPIRE value does not overflow or expire early") {
    FakeClock clock;
    KVStore store(KVStore::kUnlimited, clock.fn());

    store.set("longlived", "ok");
    CHECK(store.expire("longlived", std::numeric_limits<std::int64_t>::max()));
    CHECK(store.ttl("longlived") > 0);

    clock.advance(std::chrono::hours(24 * 365));
    CHECK_EQ(store.get("longlived").value(), std::string("ok"));
    CHECK(store.ttl("longlived") > 0);
}

TEST_CASE("LRU eviction order and MRU touch on GET, SET, EXISTS, EXPIRE") {
    FakeClock clock;
    KVStore store(3, clock.fn());

    store.set("a", "1");
    store.set("b", "2");
    store.set("c", "3");
    // MRU -> LRU: c, b, a
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"c", "b", "a"}));

    // GET touches 'a' -> a, c, b
    CHECK_EQ(store.get("a").value(), std::string("1"));
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"a", "c", "b"}));

    // EXISTS touches 'b' -> b, a, c
    CHECK_EQ(store.exists({"b"}), std::size_t{1});
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"b", "a", "c"}));

    // EXPIRE touches 'c' -> c, b, a
    CHECK(store.expire("c", 60));
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"c", "b", "a"}));

    // Inserting 'd' evicts LRU 'a' -> d, c, b
    store.set("d", "4");
    CHECK(!store.get("a").has_value());
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"d", "c", "b"}));
    CHECK(store.debugCheckInvariants());

    // Overwriting existing key 'b' via SET updates value, clears TTL, and moves to front without evicting
    CHECK(store.expire("b", 10));
    store.set("b", "22");
    CHECK_EQ(store.ttl("b"), std::int64_t{-1});
    CHECK_EQ(store.get("b").value(), std::string("22"));
    CHECK_EQ(store.size(), std::size_t{3});
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"b", "d", "c"}));
    CHECK(store.debugCheckInvariants());
}

TEST_CASE("LRU capacity 0 and capacity 1 edge cases") {
    FakeClock clock;

    KVStore zeroCap(0, clock.fn());
    zeroCap.set("a", "1");
    CHECK_EQ(zeroCap.size(), std::size_t{0});
    CHECK(!zeroCap.get("a").has_value());
    CHECK(!zeroCap.expire("a", 10));
    CHECK_EQ(zeroCap.ttl("a"), std::int64_t{-2});
    CHECK(zeroCap.debugCheckInvariants());

    KVStore oneCap(1, clock.fn());
    oneCap.set("a", "1");
    CHECK_EQ(oneCap.size(), std::size_t{1});
    // Overwriting same key does not evict itself
    oneCap.set("a", "1b");
    CHECK_EQ(oneCap.get("a").value(), std::string("1b"));
    CHECK_EQ(oneCap.size(), std::size_t{1});
    // Adding a second key evicts 'a'
    oneCap.set("b", "2");
    CHECK(!oneCap.get("a").has_value());
    CHECK_EQ(oneCap.get("b").value(), std::string("2"));
    CHECK_EQ(oneCap.size(), std::size_t{1});
    CHECK(oneCap.debugCheckInvariants());
}

TEST_CASE("Map and LRU list stay in sync across del, lazy expiry, and eviction") {
    FakeClock clock;
    KVStore store(3, clock.fn());

    store.set("k1", "v1");
    store.set("k2", "v2");
    store.set("k3", "v3");
    CHECK(store.expire("k2", 5));
    CHECK(store.debugCheckInvariants());

    // DEL removes from both map and list
    CHECK_EQ(store.del({"k1"}), std::size_t{1});
    CHECK_EQ(store.size(), std::size_t{2});
    CHECK_EQ(store.lruKeys().size(), std::size_t{2});
    CHECK(store.debugCheckInvariants());

    // Lazy expiry removes k2 from both map and list
    clock.advance(5s);
    CHECK_EQ(store.exists({"k2"}), std::size_t{0});
    CHECK_EQ(store.size(), std::size_t{1});
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"k3"}));
    CHECK(store.debugCheckInvariants());

    // Fill to capacity and trigger eviction
    store.set("k4", "v4");
    store.set("k5", "v5");
    store.set("k6", "v6");
    CHECK_EQ(store.size(), std::size_t{3});
    CHECK_EQ(store.lruKeys(), (std::vector<std::string>{"k6", "k5", "k4"}));
    CHECK(store.debugCheckInvariants());
}

TEST_CASE("KVStore purgeExpired clears expired entries and keeps map/list in sync") {
    FakeClock clock;
    KVStore store(KVStore::kUnlimited, clock.fn());

    store.set("keep", "1");
    store.set("drop1", "2");
    store.set("drop2", "3");
    CHECK(store.expire("drop1", 5));
    CHECK(store.expire("drop2", 10));

    clock.advance(6s);
    CHECK_EQ(store.purgeExpired(), std::size_t{1});
    CHECK_EQ(store.size(), std::size_t{2});
    CHECK(store.debugCheckInvariants());

    clock.advance(4s);
    CHECK_EQ(store.purgeExpired(), std::size_t{1});
    CHECK_EQ(store.size(), std::size_t{1});
    CHECK_EQ(store.get("keep").value(), std::string("1"));
    CHECK(store.debugCheckInvariants());
}

TEST_CASE("CommandDispatcher EXPIRE and TTL commands") {
    KVStore store;
    CommandDispatcher dispatcher(store);

    CHECK_EQ(dispatcher.execute({"TTL", "missing"}), std::string("(integer) -2"));
    CHECK_EQ(dispatcher.execute({"SET", "k", "v"}), std::string("OK"));
    CHECK_EQ(dispatcher.execute({"TTL", "k"}), std::string("(integer) -1"));
    CHECK_EQ(dispatcher.execute({"EXPIRE", "k", "100"}), std::string("(integer) 1"));
    CHECK(dispatcher.execute({"TTL", "k"}).rfind("(integer) ", 0) == 0);
    CHECK_EQ(dispatcher.execute({"EXPIRE", "k", "0"}), std::string("(integer) 1"));
    CHECK_EQ(dispatcher.execute({"TTL", "k"}), std::string("(integer) -2"));
    CHECK_EQ(dispatcher.execute({"EXPIRE", "k", "bad"}).rfind("(error)", 0), std::size_t{0});
}
