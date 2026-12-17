#include "deepglow/pool_policy.hpp"

#include <algorithm>
#include <numeric>

namespace deepglow {

namespace {
std::uint64_t mix(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}
}  // namespace

std::uint64_t pool_owner_key(std::int64_t object_id, std::int64_t effect_id, int index) {
    std::uint64_t k = mix(static_cast<std::uint64_t>(object_id));
    k = mix(k ^ static_cast<std::uint64_t>(effect_id));
    k = mix(k ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(index)));
    return k != 0 ? k : 1;
}

std::vector<std::size_t> pool_evictions(const std::vector<PoolEntry>& entries, std::uint64_t frame, std::uint64_t owner,
                                        std::uint64_t max_age, std::size_t idle_limit) {
    std::vector<bool> drop(entries.size(), false);
    std::vector<std::size_t> idle;  // 今回使わず、まだ残すもの
    std::size_t idle_bytes = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const PoolEntry& e = entries[i];
        if (e.last_used == frame) continue;
        const std::uint64_t age = frame > e.last_used ? frame - e.last_used : 0;
        if (pool_stale_for_owner(e, frame, owner) || age > max_age) {
            drop[i] = true;
        } else {
            idle.push_back(i);
            idle_bytes += e.bytes;
        }
    }
    if (idle_bytes > idle_limit) {
        // 使われていない期間が長いものから (同じなら大きいものから)
        std::sort(idle.begin(), idle.end(), [&](std::size_t a, std::size_t b) {
            if (entries[a].last_used != entries[b].last_used) return entries[a].last_used < entries[b].last_used;
            if (entries[a].bytes != entries[b].bytes) return entries[a].bytes > entries[b].bytes;
            return a < b;
        });
        for (std::size_t i : idle) {
            if (idle_bytes <= idle_limit) break;
            drop[i] = true;
            idle_bytes -= entries[i].bytes;
        }
    }
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < drop.size(); ++i)
        if (drop[i]) out.push_back(i);
    return out;
}

std::size_t pool_idle_limit(std::uint64_t budget, std::uint64_t usage, std::size_t idle_bytes, std::size_t fallback) {
    if (budget == 0) return fallback;
    const std::uint64_t cap = budget / 20 * 17;  // 85 %
    const std::uint64_t others = usage > idle_bytes ? usage - idle_bytes : 0;
    if (cap <= others) return 0;
    const std::uint64_t room = cap - others;
    return room > static_cast<std::uint64_t>(SIZE_MAX) ? SIZE_MAX : static_cast<std::size_t>(room);
}

}  // namespace deepglow
