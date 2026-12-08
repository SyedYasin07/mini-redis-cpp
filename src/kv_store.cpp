#include "miniredis/kv_store.hpp"

#include <charconv>
#include <string_view>
#include <unordered_set>

namespace miniredis {
namespace {

bool parseInt64(std::string_view sv, std::int64_t& out) {
    if (sv.empty()) {
        return false;
    }
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    auto [ptr, ec] = std::from_chars(begin, end, out);
    return ec == std::errc{} && ptr == end;
}

bool addChecked(std::int64_t a, std::int64_t b, std::int64_t& out) {
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    if (b > 0 && a > kMax - b) {
        return false;
    }
    if (b < 0 && a < kMin - b) {
        return false;
    }
    out = a + b;
    return true;
}

bool subChecked(std::int64_t a, std::int64_t b, std::int64_t& out) {
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    if (b > 0 && a < kMin + b) {
        return false;
    }
    if (b < 0 && a > kMax + b) {
        return false;
    }
    out = a - b;
    return true;
}

KVStore::TimePoint computeDeadlineSafe(KVStore::TimePoint now, std::int64_t seconds) {
    // Guard against steady_clock::duration (typically nanoseconds) overflow on huge TTLs.
    constexpr auto kMaxTime = KVStore::TimePoint::max();
    if (now >= KVStore::TimePoint{}) {
        const auto maxDuration = kMaxTime - now;
        const auto maxSeconds =
            std::chrono::duration_cast<std::chrono::seconds>(maxDuration).count();
        if (seconds >= maxSeconds) {
            return kMaxTime;
        }
        return now + std::chrono::seconds(seconds);
    }

    // Defensive path if a custom FakeClock uses negative time_points before epoch.
    constexpr auto kMaxRepSeconds =
        std::chrono::duration_cast<std::chrono::seconds>(KVStore::Clock::duration::max()).count();
    if (seconds >= kMaxRepSeconds) {
        return kMaxTime;
    }
    const auto delta = std::chrono::duration_cast<KVStore::Clock::duration>(
        std::chrono::seconds(seconds));
    if (now > kMaxTime - delta) {
        return kMaxTime;
    }
    return now + delta;
}

}  // namespace

KVStore::KVStore(std::size_t maxCapacity, ClockFn clock)
    : maxCapacity_(maxCapacity),
      clock_(clock ? std::move(clock) : ClockFn([] { return Clock::now(); })) {}

bool KVStore::isExpired(const Entry& entry, TimePoint now) const noexcept {
    return entry.expiresAt.has_value() && *entry.expiresAt <= now;
}

void KVStore::eraseEntry(EntryMap::iterator it) {
    lru_.erase(it->second.lruIt);
    entries_.erase(it);
}

KVStore::EntryMap::iterator KVStore::findLive(const std::string& key, TimePoint now) {
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return entries_.end();
    }
    if (isExpired(it->second, now)) {
        eraseEntry(it);
        return entries_.end();
    }
    return it;
}

void KVStore::touch(EntryMap::iterator it) {
    // Move accessed key's node to the front of lru_ in O(1) without reallocating.
    lru_.splice(lru_.begin(), lru_, it->second.lruIt);
}

void KVStore::evictIfNeeded() {
    if (entries_.size() < maxCapacity_) {
        return;
    }
    // Prefer reclaiming already-expired keys before evicting a live LRU entry.
    purgeExpired();
    while (entries_.size() >= maxCapacity_ && !lru_.empty()) {
        const std::string& lruKey = lru_.back();
        entries_.erase(lruKey);
        lru_.pop_back();
    }
}

void KVStore::set(std::string key, std::string value) {
    if (maxCapacity_ == 0) {
        return;
    }

    const TimePoint now = clock_();
    if (auto it = findLive(key, now); it != entries_.end()) {
        it->second.value = std::move(value);
        it->second.expiresAt.reset();  // SET clears any existing TTL
        touch(it);
        return;
    }

    evictIfNeeded();
    lru_.push_front(key);
    entries_.emplace(std::move(key), Entry{std::move(value), std::nullopt, lru_.begin()});
}

std::optional<std::string> KVStore::get(const std::string& key) {
    const TimePoint now = clock_();
    auto it = findLive(key, now);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    touch(it);
    return it->second.value;
}

std::size_t KVStore::del(const std::vector<std::string>& keys) {
    const TimePoint now = clock_();
    std::size_t removed = 0;
    for (const auto& key : keys) {
        if (auto it = findLive(key, now); it != entries_.end()) {
            eraseEntry(it);
            ++removed;
        }
    }
    return removed;
}

std::size_t KVStore::exists(const std::vector<std::string>& keys) {
    const TimePoint now = clock_();
    std::size_t count = 0;
    for (const auto& key : keys) {
        if (auto it = findLive(key, now); it != entries_.end()) {
            touch(it);
            ++count;
        }
    }
    return count;
}

std::optional<std::int64_t> KVStore::applyIntOp(const std::string& key,
                                                std::int64_t delta,
                                                bool isAdd,
                                                std::string& error) {
    if (maxCapacity_ == 0) {
        // Capacity 0 stores nothing; compute without persisting or overflow-check against 0.
        std::int64_t updated = 0;
        const bool ok = isAdd ? addChecked(0, delta, updated) : subChecked(0, delta, updated);
        if (!ok) {
            error = "ERR increment or decrement would overflow";
            return std::nullopt;
        }
        return updated;
    }

    const TimePoint now = clock_();
    auto it = findLive(key, now);

    std::int64_t current = 0;
    if (it != entries_.end()) {
        if (!parseInt64(it->second.value, current)) {
            error = "ERR value is not an integer or out of range";
            return std::nullopt;
        }
    }

    std::int64_t updated = 0;
    const bool ok = isAdd ? addChecked(current, delta, updated) : subChecked(current, delta, updated);
    if (!ok) {
        error = "ERR increment or decrement would overflow";
        return std::nullopt;
    }

    if (it != entries_.end()) {
        it->second.value = std::to_string(updated);
        touch(it);
    } else {
        evictIfNeeded();
        lru_.push_front(key);
        entries_.emplace(key, Entry{std::to_string(updated), std::nullopt, lru_.begin()});
    }
    return updated;
}

std::optional<std::int64_t> KVStore::incrBy(const std::string& key, std::int64_t delta, std::string& error) {
    return applyIntOp(key, delta, true, error);
}

std::optional<std::int64_t> KVStore::decrBy(const std::string& key, std::int64_t delta, std::string& error) {
    return applyIntOp(key, delta, false, error);
}

bool KVStore::expire(const std::string& key, std::int64_t seconds) {
    const TimePoint now = clock_();
    auto it = findLive(key, now);
    if (it == entries_.end()) {
        return false;
    }
    if (seconds <= 0) {
        eraseEntry(it);
        return true;
    }
    it->second.expiresAt = computeDeadlineSafe(now, seconds);
    touch(it);
    return true;
}

std::int64_t KVStore::ttl(const std::string& key) {
    const TimePoint now = clock_();
    auto it = findLive(key, now);
    if (it == entries_.end()) {
        return -2;
    }
    if (!it->second.expiresAt.has_value()) {
        return -1;
    }
    const auto remaining = *it->second.expiresAt - now;
    return std::chrono::duration_cast<std::chrono::seconds>(remaining).count();
}

std::size_t KVStore::purgeExpired() {
    const auto now = clock_();           // use your actual clock member name
    std::size_t removed = 0;
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        if (isExpired(it->second, now)) {
            lru_.erase(it->second.lruIt);   // remove from the list first
            it = entries_.erase(it);        // erase returns the next iterator
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

std::vector<std::string> KVStore::lruKeys() const {
    return {lru_.begin(), lru_.end()};
}

bool KVStore::debugCheckInvariants() const {
    if (entries_.size() != lru_.size() || entries_.size() > maxCapacity_) {
        return false;
    }
    std::unordered_set<std::string> seen;
    for (auto listIt = lru_.begin(); listIt != lru_.end(); ++listIt) {
        if (!seen.insert(*listIt).second) {
            return false;
        }
        auto mapIt = entries_.find(*listIt);
        if (mapIt == entries_.end() || mapIt->second.lruIt != listIt) {
            return false;
        }
    }
    return true;
}

}  // namespace miniredis
