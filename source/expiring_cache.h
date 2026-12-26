// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
namespace CubaseMcp {
// Bounded worker-side cache. Callers include source identities in the key;
// expiration also discovers changes that a source cannot notify us about.
template<class T> class ExpiringCache {
public:
    using Clock = std::chrono::steady_clock;
    explicit ExpiringCache (size_t capacity, Clock::duration ttl) : capacity (capacity), ttl (ttl) {}
    std::optional<T> get (const std::string& key, Clock::time_point now = Clock::now ()) {
        std::lock_guard<std::mutex> lock (mutex);
        auto it = entries.find (key);
        if (it == entries.end ()) return {};
        if (now >= it->second.expires) { entries.erase (it); return {}; }
        return it->second.value;
    }
    void put (std::string key, T value, Clock::time_point now = Clock::now ()) {
        std::lock_guard<std::mutex> lock (mutex);
        for (auto it = entries.begin (); it != entries.end (); )
            if (now >= it->second.expires) it = entries.erase (it); else ++it;
        if (!capacity) return;
        if (!entries.count (key) && entries.size () >= capacity) {
            auto oldest = entries.begin ();
            for (auto it = entries.begin (); it != entries.end (); ++it)
                if (it->second.expires < oldest->second.expires) oldest = it;
            entries.erase (oldest);
        }
        entries.insert_or_assign (std::move (key), Entry {std::move (value), now + ttl});
    }
private:
    struct Entry { T value; Clock::time_point expires; };
    std::mutex mutex;
    std::map<std::string, Entry> entries;
    size_t capacity;
    Clock::duration ttl;
};
}
