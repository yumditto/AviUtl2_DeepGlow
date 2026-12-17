#include <algorithm>
#include <cstdint>
#include <vector>

#include "deepglow/pool_policy.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
// plugin の TexturePool と同じ借り方をする模型 (大きさは bytes で区別する)
struct Model {
    struct Item {
        PoolEntry e;
        bool in_use = false;
    };
    std::vector<Item> items;
    std::uint64_t frame = 0, owner = 0;
    int created = 0;
    void begin(std::uint64_t o) {
        ++frame;
        owner = o;
        for (auto& t : items) t.in_use = false;
    }
    void acquire(std::size_t bytes) {
        for (int pass = 0; pass < 2; ++pass)
            for (auto& t : items)
                if (!t.in_use && t.e.bytes == bytes && (pass == 1 || t.e.owner == owner)) {
                    t.in_use = true;
                    t.e.owner = owner;
                    t.e.last_used = frame;
                    return;
                }
        // 作る前に、同じ持ち主の要らなくなったものを手放す
        std::erase_if(items, [&](const Item& t) { return !t.in_use && pool_stale_for_owner(t.e, frame, owner); });
        items.push_back({PoolEntry{bytes, owner, frame}, true});
        ++created;
    }
    void end(std::uint64_t max_age, std::size_t limit) {
        std::vector<PoolEntry> es;
        for (auto& t : items) es.push_back(t.e);
        auto drop = pool_evictions(es, frame, owner, max_age, limit);
        for (auto it = drop.rbegin(); it != drop.rend(); ++it) items.erase(items.begin() + static_cast<std::ptrdiff_t>(*it));
    }
    std::size_t total() const {
        std::size_t s = 0;
        for (auto& t : items) s += t.e.bytes;
        return s;
    }
};
// 半径 r のときに借りる大きさ (r ごとに違う 4 枚)
std::vector<std::size_t> set_for(int r) {
    const std::size_t u = static_cast<std::size_t>(r) * 4u;
    return {1000u + u, 1001u + u, 1002u + u, 1003u + u};
}
std::size_t set_bytes(int r) {
    std::size_t s = 0;
    for (auto b : set_for(r)) s += b;
    return s;
}
}  // namespace

TEST_CASE("pool_owner_key: 0 にならない・中身で変わる") {
    CHECK(pool_owner_key(0, 0, 0) != 0);
    CHECK(pool_owner_key(1, 2, 0) != pool_owner_key(1, 2, 1));
    CHECK(pool_owner_key(1, 2, 0) != pool_owner_key(2, 2, 0));
    CHECK(pool_owner_key(1, 2, 0) != pool_owner_key(1, 3, 0));
    CHECK(pool_owner_key(5, 7, 3) == pool_owner_key(5, 7, 3));
}

TEST_CASE("pool_evictions: 今回使ったものは残し、同じ持ち主の使わなかったもの・古いものを手放す") {
    std::vector<PoolEntry> e = {
        {100, 1, 10},  // 今回使った
        {100, 1, 9},   // 同じ持ち主、今回使わず → 手放す
        {100, 2, 9},   // 別の持ち主、新しい → 残す
        {100, 2, 2},   // 別の持ち主、古い (age 8 > 5) → 手放す
        {100, 0, 9},   // 持ち主不明 → 残す
    };
    auto d = pool_evictions(e, 10, 1, 5, 1u << 30);
    CHECK((d == std::vector<std::size_t>{1, 3}));
    // 持ち主 0 (不明) の処理では、同じ持ち主の規則は使わない
    d = pool_evictions(e, 10, 0, 5, 1u << 30);
    CHECK((d == std::vector<std::size_t>{3}));
}

TEST_CASE("pool_evictions: 使わなかったものが上限を超えたら、古いものから手放す") {
    std::vector<PoolEntry> e = {
        {500, 1, 10},  // 今回使った (上限に数えない)
        {100, 2, 7},
        {300, 3, 5},
        {200, 4, 7},
        {50, 5, 9},
    };
    // 使わなかった合計 650。上限 400 → 最も古い 300 (last 5) を手放すと 350 で収まる
    CHECK((pool_evictions(e, 10, 1, 100, 400) == std::vector<std::size_t>{2}));
    // 上限 200 → 300、次に古い 7 の中から大きい 200 → 150 で収まる
    CHECK((pool_evictions(e, 10, 1, 100, 200) == std::vector<std::size_t>{2, 3}));
    // 上限 0 → 使わなかったものは全部
    CHECK((pool_evictions(e, 10, 1, 100, 0) == std::vector<std::size_t>{1, 2, 3, 4}));
    CHECK(pool_evictions({}, 1, 1, 1, 0).empty());
}

TEST_CASE("pool_idle_limit: GPU のメモリの 85% に収まる分だけ") {
    CHECK(pool_idle_limit(0, 123, 45, 777) == 777);  // 情報が無い
    // budget 1000 → 850。本体などが 600 (使用 700 のうち 100 が使っていないもの) → 250 まで
    CHECK(pool_idle_limit(1000, 700, 100, 777) == 250);
    CHECK(pool_idle_limit(1000, 900, 0, 777) == 0);   // もう超えている
    CHECK(pool_idle_limit(1000, 50, 100, 777) == 850);  // 使用量の方が小さい (数え方のずれ)
}

TEST_CASE("pool 模型: スライダーを動かしても溜まらない (S17)") {
    Model m;
    const std::uint64_t obj = pool_owner_key(1, 1, 0);
    std::size_t peak = 0;
    // 半径 100 → 900 (50 ずつ) → 100 に戻す
    std::vector<int> seq;
    for (int r = 100; r <= 900; r += 50) seq.push_back(r);
    for (int i = 0; i < 5; ++i) seq.push_back(100);
    for (int r : seq) {
        m.begin(obj);
        for (auto b : set_for(r)) m.acquire(b);
        peak = std::max(peak, m.total());
        m.end(300, 1u << 30);
        CHECK(m.total() == set_bytes(r));  // 処理の後は今の大きさの分だけ
    }
    CHECK(peak <= set_bytes(900));  // 作る前に古いものを手放すので、2 組が同時に残らない
}

TEST_CASE("pool 模型: 大きさが変わらないオブジェクトが複数あれば、作り直さずに使い回す") {
    Model m;
    const std::uint64_t a = pool_owner_key(1, 1, 0), b = pool_owner_key(2, 1, 0), c = pool_owner_key(3, 1, 0);
    for (int f = 0; f < 50; ++f) {
        for (auto [o, r] : {std::pair{a, 100}, std::pair{b, 100}, std::pair{c, 300}}) {
            m.begin(o);
            for (auto s : set_for(r)) m.acquire(s);
            m.end(300, 1u << 30);
        }
    }
    // 同じ大きさの a・b は 1 組を順に使い回す (GPU は出した順に処理するので安全。1.4.0 と同じ)。
    // 作るのは最初の 1 回 (100 と 300 の 4 枚ずつ) だけ
    CHECK(m.created == 8);
    CHECK(m.total() == set_bytes(100) + set_bytes(300));
}

TEST_CASE("pool 模型: 消えたオブジェクトの分は max_age 回で手放す") {
    Model m;
    const std::uint64_t a = pool_owner_key(1, 1, 0), b = pool_owner_key(2, 1, 0);
    m.begin(a);
    for (auto s : set_for(500)) m.acquire(s);
    m.end(10, 1u << 30);
    for (int f = 0; f < 12; ++f) {
        m.begin(b);
        for (auto s : set_for(100)) m.acquire(s);
        m.end(10, 1u << 30);
    }
    CHECK(m.total() == set_bytes(100));
}
