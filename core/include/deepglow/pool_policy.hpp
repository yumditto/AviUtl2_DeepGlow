#pragma once
// 作業用テクスチャの置き場 (plugin の TexturePool) をいつ手放すか (S17)。D3D に依存しない計算だけ。
//
// 1.4.3 までは「300 回使われなかったら手放す」だけだったので、半径などのスライダーを動かすと、
// 値ごとに違う大きさのテクスチャが溜まり続けた (半径 100 → 900 を 50 ずつで 2.3 GB)。
// GPU のメモリがあふれると、軽い値に戻しても遅いまま・本体が落ちる、になる。
// そこで、同じオブジェクトが前に使っていて今回使わなかったもの (大きさが変わった) はすぐ手放す。
#include <cstddef>
#include <cstdint>
#include <vector>

namespace deepglow {

struct PoolEntry {
    std::size_t bytes = 0;
    std::uint64_t owner = 0;      // 最後に使った処理の持ち主 (pool_owner_key)。0 = 不明
    std::uint64_t last_used = 0;  // 最後に使った処理の番号
};

// 持ち主の鍵: 描くオブジェクト・このエフェクト・個別オブジェクトの番号から作る。0 にはならない
std::uint64_t pool_owner_key(std::int64_t object_id, std::int64_t effect_id, int index);

// 同じ持ち主が前に使っていて、今回の処理 (frame) では使っていないもの = 大きさが変わって要らなくなったもの
inline bool pool_stale_for_owner(const PoolEntry& e, std::uint64_t frame, std::uint64_t owner) {
    return owner != 0 && e.owner == owner && e.last_used != frame;
}

// 処理の終わりに手放すものの番号 (昇順)
//  1. 今回の処理で使ったものは残す
//  2. 同じ持ち主の、今回使わなかったものは手放す
//  3. max_age 回より長く使われていないものは手放す
//  4. 残った「今回使わなかったもの」の合計が idle_limit を超えたら、使われていない期間が長いものから手放す
std::vector<std::size_t> pool_evictions(const std::vector<PoolEntry>& entries, std::uint64_t frame, std::uint64_t owner,
                                        std::uint64_t max_age, std::size_t idle_limit);

// 今回使わなかったものを取っておいてよい量。
// GPU のメモリの情報があれば (budget > 0)、プロセス全体 (本体を含む) の使用量が budget の 85% に収まる分だけ。
// 無ければ fallback
std::size_t pool_idle_limit(std::uint64_t budget, std::uint64_t usage, std::size_t idle_bytes, std::size_t fallback);

}  // namespace deepglow
