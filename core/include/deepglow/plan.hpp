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

// 幅・高さを偶数に切り上げた大きさ (キャンバスの段 0 の大きさ。1.4.0 と同じ)
Size even_size(Size s);

// 余白 margin を上下左右に付けた大きさ
Size expanded_size(Size src, int margin);

// オブジェクトの画像の周りに付ける余白 (px)。左右に x ずつ、上下に y ずつ (1.8.2。1.8.1 までは上下左右同じ)
struct Margin {
    int x = 0;
    int y = 0;
    friend bool operator==(const Margin&, const Margin&) = default;
};
Size expanded_size(Size src, Margin margin);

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

// 段を中心に揃えたピラミッド (S8)。段 i+1 の画素 k は段 i の画素 2k + o, 2k + 1 + o に対応する (o は 0 か -1)。
// o は「段 i でのキャンバス中心の位置」を四捨五入した整数の偶奇で決め、どの段でもキャンバス中心が同じ形 (画素の境目 / 中心) に来るようにする。
// 余白は各段で 1px 以下 (S7 までは 2^(段数-1) の倍数まで広げていた)
struct Pyramid {
    std::vector<Size> size;       // 段ごとの大きさ
    std::vector<double> cx, cy;   // 段ごとのキャンバス中心の位置 (その段の px)
    std::vector<int> ox, oy;      // 段 i を作るときの o (段 0 は 0)
};
Pyramid make_pyramid(Size work, double center_x, double center_y, int levels);

// 段 0 の px → 段 level の uv の変換 (uv = px × s[0..1] + s[2..3])。シェーダの l0_s / ray_s と同じ形
void level_uv_map(const Pyramid& p, int level, float s[4]);

// 光の元が 0 でないかもしれない範囲 (S16)。x0 <= x < x1, y0 <= y < y1 (その段の px)。この外は光の元がちょうど 0 なので、
// シェーダは読まずに 0 として扱う (読んでも 0 になる所を飛ばすだけなので、結果は同じ)
struct PixelRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x0 >= x1 || y0 >= y1; }
    friend bool operator==(const PixelRect&, const PixelRect&) = default;
};
PixelRect full_rect(Size s);
// 上下左右に by 広げて bounds (0..幅, 0..高さ) に収める
PixelRect expand_rect(PixelRect r, int by, Size bounds);
PixelRect expand_rect(PixelRect r, int bx, int by, Size bounds);
// 段 i-1 で範囲 r の外が 0 なら、cs_down で作る段 i (大きさ dst、ずれ o) で 0 でないかもしれない範囲
// (cs_down は段 i-1 の画素 2k + o - 2 〜 2k + o + 3 を読む。1px ずつ余裕を持たせる)
PixelRect down_rect(PixelRect r, int ox, int oy, Size dst);
// ピラミッドの各段の範囲 (段 0 = r0)
std::vector<PixelRect> level_rects(const Pyramid& p, PixelRect r0);

// GPU のスレッドグループ数 (n 画素を group 画素ずつ。端数は切り上げ)
int dispatch_count(int n, int group);

}  // namespace deepglow
