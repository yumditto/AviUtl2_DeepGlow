#pragma once
// グローの計画: 設定から、GPU に渡す値 (余白・光の層ごとの作業空間・段数・段ごとの重み・品質) を決める。
//
// 段と重み (S2):
//   段 i は 1/2^i に縮小して小さいガウスでぼかした画像で、作業空間で見ると σ_i ≈ level_sigma0 × 2^i のぼけ。
//   指数 (物理的) : 段 i の重み w_i ∝ 2^(i(2 - p)) で、和は 1 / r^p で減衰する光。p = 2 (逆二乗) なら全段同じ重み。
//                   最後の段は半径の端数に合わせて薄くし、半径を動かしても段の切り替わりで飛ばない。
//   ガウス        : σ = 半径/2 の 1 つのガウス。隣り合う 2 段を端数で混ぜる (光の総量は元画像と同じ)。
//
// 光の層 (S3.1): 丸いグロー (main) と、アナモルフィックの筋 (streak) の 2 つ。どちらも次の「作業空間」で作る。
//   作業空間は、角度 θ に回した軸ごとに縮めた空間 (縮める率 s ≤ 1)。縮めた方向ほど光が長く伸びる。
//   キャンバス座標 x → 作業空間 u:  u = A (x - キャンバス中心) + origin,  A = S R(-θ)
//   S8: 作業空間はキャンバスを回した範囲そのまま (縦横比を使うときは偶数に揃える)。段は make_pyramid で中心に揃える
//   (余白は各段 1px 以下)。キャンバス中心はどの段でも同じ形で画素に乗るので、縦横比を動かしても格子がずれない。
//   作業空間を作るときは、作業空間の 1 画素が覆うキャンバスの範囲 (長さ = 1/s) を、段 0 から長さぶん読んで平均する。
//
// 品質 (S3): ぼかしの σ・タップ数、縮小と拡大の方式。ダウンサンプリング: 下の段を飛ばし、粗い段から光を作る。
#include <array>
#include <vector>

#include "deepglow/color.hpp"
#include "deepglow/plan.hpp"

namespace deepglow {

enum class GlowMode { Exponential = 0, Gaussian = 1 };
enum class Quality { Low = 0, Standard = 1, High = 2 };

struct QualityParams {
    double blur_sigma = 1.0;    // 各段のガウス σ (その段の画素単位)
    int taps = 2;               // 片側のタップ数 (低・標準 2、高 4)
    bool down13 = true;         // 縮小: true = 13 タップ, false = 線形補間 4 回 (4x4 平均。S11)
    bool up_tent = true;        // 拡大: true = テント 9 タップ, false = 線形補間 1 回
    double level_sigma0 = 1.25; // 段 0 のぼけ幅 (作業空間の px)。ぼかしと縮小のぼけを合わせた見積もり
};
QualityParams quality_params(Quality q);

// 各段のガウス (S11): cs_upcombine で 2 次元のまま読む。隣り合う 2 タップを線形補間 1 回で読む「組」にする。
// bk0 = (中心の重み, 1 つ目の組の位置, 重み, 2 つ目の組の位置), bk1 = (2 つ目の組の重み, 組の数, -, -)。
// 重みの和は 1 (片側の組は最大 2 つ = 5x5 回の読み取り)
struct BlurKernel {
    float bk0[4] = {1, 0, 0, 0};
    float bk1[4] = {0, 0, 0, 0};
};
BlurKernel blur_kernel(double sigma, int taps);
// blur_tex (シェーダ) が書く画素から何 px 離れた画素まで読むか (組の位置 + 線形補間の 1 + 余裕 1)。S16
int blur_reach(const BlurKernel& k);
// 光の元 (キャンバスの段 0) を、0 でない範囲から何 px 外まで書いておけばよいか (S16)。
// 段 1 の縮小は範囲 + 7px まで、段 0 のぼかし (範囲を blur_reach 広げた所で、さらに blur_reach 先) まで読む
int write_guard(const BlurKernel& k);

// 光の強さの基準 (露出 0 のとき)。見た目で決めた値 (tools/simulate_glow.py)
inline constexpr double kBaseGain = 0.25;    // 指数: 1 段あたり
inline constexpr double kGaussGain = 1.0;    // ガウス: 全体 (元画像と同じ光の量)
inline constexpr double kStreakGain = 0.15;  // 筋: 1 段あたり (強さ 0 のとき)。細さの平方根で割って使う
// 光が見えなくなるまでの余白の係数 (最後の段の σ = 半径/2 の 4σ。縁が 8bit の 1/2 段未満になる値)
inline constexpr double kTailFactor = 2.0;
// 縦横比の効き: 0 / 2 で長い方と短い方の比が 2^kAspectStops (= 1:8) になる。光の幅を残してグロー感を保つ
inline constexpr double kAspectStops = 3.0;
// 筋の太さ: 0 → 1:2^kStreakThinStops (= 1:128)、1 → 1:2
inline constexpr double kStreakThinStops = 7.0;
// 作業空間を作るとき 1 画素あたり読む最大回数 (= 縮める率の下限 1/128 に対応)
inline constexpr int kMaxWarpTaps = 128;
inline constexpr double kRayGain = 0.15;    // 光条: 1 段あたり (強さ 0 のとき)。細さの平方根で割って使う (S10)
inline constexpr int kMaxRayLines = 6;      // 光条の線 (2 本で 1 本の線) の最大数 = 12 本
inline constexpr double kRayThinMin = 3.0;    // 光条の太さ 1 のとき 1:2^3
inline constexpr double kRayThinStops = 2.0;  // 光条の太さ 0 で、さらに 2^2 細く (1:32)
inline constexpr int kFuseMinLevels = 4;    // 段 0 を合成で作るのは段がこれ以上のとき (S14)

struct StreakSettings {
    bool enabled = false;
    double length = 3.0;     // 長さ (半径の何倍か)
    double thickness = 0.35; // 太さ 0〜1
    double angle_deg = 0.0;  // 向き (0 = 横)
};

// 光条 (S10): 明るい点から 本数 / 2 本の線を、角度を等分にずらして重ねる
struct RaySettings {
    bool enabled = false;
    int count = 6;            // 4 / 6 / 8 / 12
    double length = 4.0;      // 半径の何倍か
    double thickness = 0.5;   // 0〜1
    double falloff = 2.75;    // 減衰 (指数の p)
    double angle_deg = 0.0;   // 1 本目の線の向き
    double short_ratio = 1.0; // 1 本おきの線の長さ (0〜1。0 なら 1 本おきの線を作らない)
};

// 光芒 (S13): オブジェクトのとき、光芒が切れないよう余白を足す
struct ShineSettings {
    bool enabled = false;
    double length = 0.5;          // 0〜0.95
    double cx = 0.0, cy = 0.0;    // 中心 (元画像の中心からの px)
};

// ティント (S5)。乗算・マルチカラーは段ごとの重みに色を掛ける (段 = 光の芯から外側へ)。
// オーバーレイ・カラー化は合成のときに光全体へかける (GPU 側)
enum class TintMode { None = 0, Multiply = 1, Overlay = 2, Colorize = 3, Multicolor = 4 };

struct TintSettings {
    TintMode mode = TintMode::None;
    Rgb color{1.0, 1.0, 1.0};              // 単色 (リニア)
    std::vector<GradientStop> gradient;    // マルチカラー: 位置 0 = 芯、1 = いちばん外側 (リニア)
    double strength = 1.0;                 // 0〜1 (0 = ティントなし)
};

struct GlowSettings {
    double radius = 100.0;  // 半径 (px)。いちばん外側の段のぼけ幅が半径の 1/2
    double falloff = 2.0;   // 減衰 p (指数のみ。2 = 逆二乗)
    GlowMode mode = GlowMode::Exponential;
    double aspect = 1.0;    // 縦横比 0〜2 (1 = 均等, 2 = 横長, 0 = 縦長)
    double angle_deg = 0.0; // 角度 (度)。縦横比の軸を回す
    Quality quality = Quality::Standard;
    int downsample = 0;     // ダウンサンプリング (0 = なし, 1 = 1/2, 2 = 1/4, 3 = 1/8)
    bool expand = true;     // オブジェクトのとき画像を広げるか
    double expand_amount = 1.0;  // 広げる量 0〜1 (S8。1 = 光が切れない量)
    StreakSettings streak;  // アナモルフィックの筋
    RaySettings rays;       // 光条 (S10)
    ShineSettings shine;    // 光芒 (S13。余白だけ)
    std::array<double, 3> rgb_radius{1.0, 1.0, 1.0};  // R/G/B の半径倍率 (S5)
    // 色収差 (半径 = True Chromatic Aberration): R の半径を (1 + a) 倍、B を 1 / (1 + a) 倍にする。光だけにかかる
    double ca_radius = 0.0;
    TintSettings tint;      // ティント (S5)
    bool view_input = false;  // 表示 = グローの入力 (段 0 を合成で作らない)
};

// キャンバス → 作業空間の変換と、作業空間を作るときの読み取り方
struct Warp {
    bool stretched = false;       // false なら A = 単位行列 (キャンバスの段 0 をそのまま使う)
    Size work;                    // 作業空間の大きさ
    float a[4] = {1, 0, 0, 1};    // A (行優先: a00 a01 a10 a11)
    float b[4] = {1, 0, 0, 1};    // B = A^-1 (作業空間 → キャンバス)
    float origin[2] = {0, 0};     // キャンバス中心が来る作業空間の位置 (px)
    int taps = 1;                 // 作業空間の 1 画素あたり、キャンバスの段 0 を読む回数
    float step[2] = {0, 0};       // 読む間隔 (キャンバスの px)
};

// S16: 段 0 を cs_warp で作る層で、キャンバスの範囲 r (この外は光の元が 0) から、作業空間の段 0 で
// 0 でないかもしれない範囲。cs_warp は作業空間の画素から B でキャンバスへ写し、step 間隔で taps 回読むので、
// r を読む線の長さの半分 + 2px 広げ、A で作業空間へ写した 4 隅を囲む (+ 余裕)
PixelRect warp_rect(PixelRect r, const Warp& w, Size canvas, Size level0);

// 光の層 1 つ分
struct GlowLayer {
    Warp warp;
    int start_level = 0;         // ダウンサンプリング: この段から光を作る (これより下の段は使わない)
    std::vector<float> weights;  // 段ごとの重み (半径倍率・ティントを掛ける前。段数 = size())。空 = この層は無し
    // GPU に渡す段ごとの重み (R, G, B)。半径倍率で段数が増えた分も含む。start_level 未満は 0
    std::vector<std::array<float, 3>> weights_rgb;
    // 段の位置 (0 = 光の芯, 1 = いちばん外側)。半径から求めた実数の段数で決める (半径を動かしても飛ばない)。
    // マルチカラーの色と、色収差 (ずらし) のずれ幅 (芯はずらさず外側ほど大きく) に使う
    std::vector<float> level_pos;
    Pyramid pyramid;             // 段の大きさ・中心合わせ (S8)
    bool empty() const { return weights_rgb.empty(); }
    int levels() const { return static_cast<int>(weights_rgb.size()); }
};

struct GlowPlan {
    int margin = 0;      // オブジェクトのとき付ける余白 (px)
    Size canvas;         // 余白を付けた後の大きさ
    QualityParams quality;
    GlowLayer main;      // 丸い (縦横比で楕円の) グロー
    GlowLayer streak;    // アナモルフィックの筋 (無効なら空)
    std::vector<GlowLayer> rays;  // 光条の線 (S10。無効なら空)
    BlurKernel kernel;   // 各段のガウス (S11)
    // 丸いグローだけ (筋・光条・「グローの入力」の表示がない)。このとき変換なしの丸いグローはキャンバスの段 0 から縮める
    bool main_only = false;
    // 丸いグローの段 0 を合成で作る (S14): 丸いグローだけ・縦横比・角度なし・開始段 0・段が kFuseMinLevels 以上
    bool fuse_level0 = false;
};

// can_expand: オブジェクトなら true (余白を付けられる)。フィルタオブジェクトは false
GlowPlan make_glow_plan(const GlowSettings& s, Size src, bool can_expand);

// 光芒の余白 (S13): 中心から距離 d の光は d / (1 - 長さ) まで伸びるので、元画像の角で一番遠くへ伸びる分
double shine_reach(Size src, const ShineSettings& s);       // 伸びる距離 (px、切り上げ前)
int shine_margin(Size src, const ShineSettings& s, double amount = 1.0);  // 伸びる距離 × 広げる量を切り上げた余白

// 縦横比 (0〜2) → 角度の軸方向と直角方向の広がり (大きい方が 1)
void aspect_axes(double aspect, double& kx, double& ky);

}  // namespace deepglow
