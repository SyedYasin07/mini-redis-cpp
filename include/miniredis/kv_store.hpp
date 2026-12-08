#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace miniredis {

// In-memory key-value store with:
// - O(1) average lookup via std::unordered_map
// - Capacity-bounded LRU eviction via std::list + list::splice
// - TTL expiration using steady_clock (injectable std::function clock for tests)
class KVStore {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using ClockFn = std::function<TimePoint()>;

    static constexpr std::size_t kUnlimited = std::numeric_limits<std::size_t>::max();

    explicit KVStore(std::size_t maxCapacity = kUnlimited,
                     ClockFn clock = [] { return Clock::now(); });

    // Inserts or overwrites key with value, clears any existing TTL, and marks MRU.
    // If maxCapacity == 0, stores nothing.
    void set(std::string key, std::string value);

    // Returns the stored value if present and not expired, marking the key MRU.
    std::optional<std::string> get(const std::string& key);

    // Deletes one or more keys (ignoring already-expired keys) and returns count deleted.
    std::size_t del(const std::vector<std::string>& keys);

    // Returns how many of the given keys exist and are not expired, marking live keys MRU.
    std::size_t exists(const std::vector<std::string>& keys);

    // Adds delta to the integer stored at key (missing/expired starts at 0).
    // Preserves existing TTL if key is alive; clears on new key. Checks 64-bit overflow.
    std::optional<std::int64_t> incrBy(const std::string& key, std::int64_t delta, std::string& error);

    // Subtracts delta from the integer stored at key (missing/expired starts at 0).
    // Preserves existing TTL if key is alive; clears on new key. Checks 64-bit overflow.
    std::optional<std::int64_t> decrBy(const std::string& key, std::int64_t delta, std::string& error);

    // Sets a TTL in seconds on an existing key and marks it MRU.
    // If seconds <= 0 and key exists, deletes the key and returns true.
    // Returns false if key does not exist (or is already expired).
    bool expire(const std::string& key, std::int64_t seconds);

    // Redis-style TTL: -2 if missing/expired, -1 if no expiry, else remaining whole seconds.
    std::int64_t ttl(const std::string& key);

    // Removes all currently expired keys from both map and LRU list; returns count removed.
    std::size_t purgeExpired();

    std::size_t size() const noexcept { return entries_.size(); }
    std::size_t capacity() const noexcept { return maxCapacity_; }

    // Inspection helpers for tests (MRU -> LRU order and map/list consistency).
    std::vector<std::string> lruKeys() const;
    bool debugCheckInvariants() const;

private:
    struct Entry {
        std::string value;
        std::optional<TimePoint> expiresAt;
        std::list<std::string>::iterator lruIt;
    };

    using EntryMap = std::unordered_map<std::string, Entry>;

    bool isExpired(const Entry& entry, TimePoint now) const noexcept;
    void eraseEntry(EntryMap::iterator it);
    EntryMap::iterator findLive(const std::string& key, TimePoint now);
    void touch(EntryMap::iterator it);
    void evictIfNeeded();
    std::optional<std::int64_t> applyIntOp(const std::string& key,
                                           std::int64_t delta,
                                           bool isAdd,
                                           std::string& error);

    std::size_t maxCapacity_;
    ClockFn clock_;
    std::list<std::string> lru_;  // front = MRU, back = LRU
    EntryMap entries_;
};

}  // namespace miniredis
