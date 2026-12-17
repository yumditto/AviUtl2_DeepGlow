#pragma once
// グロー処理の「計画」(大きさ・段数など、GPU に渡す前に決める値) の計算。
// Windows / SDK に依存しないので Linux でもテストできる。シェーダ側と式をそろえること。
#include <cstdint>
#include <vector>

namespace deepglow {

// D3D11 のテクスチャの一辺の上限
inline constexpr int kMaxTextureSize = 16384;
// ピラミッドの段数の上限 (1 段目 = 元の大きさ)
inline constexpr int kMaxLevels = 16;

struct Size {
    int width = 0;
    int height = 0;
    friend bool operator==(const Size&, const Size&) = default;
};

// 余白 margin を上下左右に付けた大きさ
Size expanded_size(Size src, int margin);

// 求めた余白を、広げた後の大きさが max_size を超えないように丸める (0 以上)
int clamp_margin(int requested, Size src, int max_size = kMaxTextureSize);

// グローの半径 (px) から、光が切れないために必要な余白 (px)。
// 逆二乗の減衰は終わりがないので「半径 × 係数」で打ち切る。係数は S2 で見た目を見て決める (今は 1.0)
int glow_margin(double radius_px, Size src, double tail_factor = 1.0, int max_size = kMaxTextureSize);

// ピラミッドの段数。段 i のぼけ幅は base_sigma × 2^i なので、最後の段が半径に届く段数にする。
// 画像の短い辺が 2px 未満になる段は作らない
int pyramid_levels(double radius_px, Size src, double base_sigma = 1.0);

// ピラミッド各段の大きさ。段 0 = src、以降は 1/2 (端数は切り上げ、最小 1px)。
// シェーダの縮小は「書く側の画素中心 → 読む側の uv」で対応させるので、奇数の大きさでもずれない
std::vector<Size> pyramid_sizes(Size src, int levels);

// GPU のスレッドグループ数 (n 画素を group 画素ずつ。端数は切り上げ)
int dispatch_count(int n, int group);

}  // namespace deepglow
