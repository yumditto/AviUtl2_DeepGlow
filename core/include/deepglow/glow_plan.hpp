#pragma once
// グローの計画: 設定から、GPU に渡す値 (余白・光の層ごとの作業空間・段数・段ごとの重み・品質) を決める。
//
// 段と重み (S2):
//   段 i は 1/2^i に縮小して小さいガウスでぼかした画像で、作業空間で見ると σ_i ≈ level_sigma0 × 2^i のぼけ。
//   指数 (物理的) : 段 i の重み w_i ∝ 2^(i(2 - p)) で、和は 1 / r^p で減衰する光。p = 2 (逆二乗) なら全段同じ重み。
//                   最後の段は半径の端数に合わせて薄くし、半径を動かしても段の切り替わりで飛ばない。
//   ガウス        : σ = 半径/2 の 1 つのガウス。隣り合う 2 段を端数で混ぜる (光の総量は元画像と同じ)。
//   絞り (1.5.0)  : 段と重みは指数と同じ。外側の段 (段 j 以上) は、ガウスの代わりに絞りの形 (多角形) の光にする。
//                   段 j の画像を、絞りの形の光 (核) と FFT でたたみ込む (IrisPlan)。段 j より内側は指数と同じガウス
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
#include "deepglow/color_space.hpp"
#include "deepglow/iris_shape.hpp"
#include "deepglow/plan.hpp"

namespace deepglow {

enum class GlowMode { Exponential = 0, Gaussian = 1, Iris = 2 };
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
// 縮める・拡大するときの重みを 3 次 B スプラインへ k (0〜1) だけ寄せたときの、ぼかしの重み (1.8.1)。
// 箱 (1/12) + 線形補間 (1/6) → B スプライン 2 回 (1/3 + 1/3) で増える分散 k × 5/12 を引いて、全体の広がりを同じにする
BlurKernel smooth_blur_kernel(double sigma, int taps, double k);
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
// 筋をなめらかに作る範囲 (1.8.1)。実数の段数がこれ以下なら全部、kStreakSmoothEnd 以上なら使わない (今までどおり)
inline constexpr double kStreakSmoothFull = 2.0;
inline constexpr double kStreakSmoothEnd = 2.4;  // プリセットの「アナモルフィック」(2.485) は今までどおり
// なめらかに作る筋が余白で切れてよい明るさ (リニア。sRGB で 2/255 くらい)
inline constexpr double kStreakCutLight = 5e-4;
inline constexpr int kFuseMinLevels = 4;    // 段 0 を合成で作るのは段がこれ以上のとき (S14)

struct StreakSettings {
    bool enabled = false;
    double length = 3.0;     // 長さ (半径の何倍か)
    double thickness = 0.35; // 太さ 0〜1
    double angle_deg = 0.0;  // 向き (0 = 横)
    double gain = 1.0;       // 強さと露出の倍率 (余白を決めるためだけに使う。1.8.1)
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
    double gain = 1.0;        // 強さと露出の倍率 (余白を決めるためだけに使う。1.8.2)
};

// 光芒 (S13): オブジェクトのとき、光芒が切れないよう余白を足す
struct ShineSettings {
    bool enabled = false;
    double length = 0.5;          // 0〜0.95
    double cx = 0.0, cy = 0.0;    // 中心 (元画像の中心からの px)
};

// ティント (S5)。乗算・マルチカラーは段ごとの重みに色を掛ける (段 = 光の芯から外側へ)。
// オーバーレイ・ソフトライト (1.9.0)・カラー化は合成のときに光全体へかける (GPU 側)
enum class TintMode { None = 0, Multiply = 1, Overlay = 2, Colorize = 3, Multicolor = 4, SoftLight = 5 };

struct TintSettings {
    TintMode mode = TintMode::None;
    Rgb color{1.0, 1.0, 1.0};              // 単色 (リニア)
    std::vector<GradientStop> gradient;    // マルチカラー: 位置 0 = 芯、1 = いちばん外側 (リニア)
    double strength = 1.0;                 // 0〜1 (0 = ティントなし)
};

// 絞りを計算する細かさ (1.10.0)。Auto = 品質で決まる (FFT 512 / 1024 に入る段。1.9.0 まで)、Half = 段 1 (1/2)、Full = 段 0 (元の解像度)
enum class IrisDetail { Auto = 0, Half = 1, Full = 2 };

// 絞り (アイリス。1.5.0): 丸いグローの外側の段を、レンズの絞りの形の光にする
struct IrisSettings {
    int blades = 6;             // 羽根の数 (3〜16。多角形の角の数)
    double roundness = 0.0;     // 丸み 0〜1 (1 = 円)
    double rotation_deg = 0.0;  // 回転 (度。1 つ目の角は真上、正で時計回り)
    double edge = 0.0;          // 輪郭のくっきり 0〜1 (1.5.1)。帯ごとに、光の量のこの割合を帯の外側の大きさの平らな形 (縁がくっきり) にする
    int count = 0;              // 重なりの数 (1.10.0)。0 = 自動 (半径に合わせて 2 倍おき)、1〜kIrisMaxSteps = この数の形を重ねる
    double spacing = 0.5;       // 重なりの間隔 0〜1 (1.10.0)。0 = 等間隔、1 = 外側ほど広い (倍々)。数を決めたときだけ使う
    IrisDetail detail = IrisDetail::Auto;  // 計算する細かさ (1.10.0)
    // 画像の形 (1.8.0): 0 より大きければ、形は多角形ではなく画像の表 (IrisShape)。値は IrisShape::reach。
    // 羽根の数は使わず、丸みは表を作るときに入れてある。回転は画像の向きを 0 として時計回り
    double image_reach = 0.0;
};

// 余白の縁の光がこれより明るいと、切れて見えるとみなす (1.8.2。元画像が全面白のときの見積もりで比べる。リニア。sRGB で 3.3 / 255)
inline constexpr double kCutLight = 1e-3;

// 余白を決めるためだけに使う値 (1.8.2)。光がどれだけ強く、どこから出るか
struct MarginHints {
    double cut = kCutLight;        // 縁に残ってよい光 (色空間が sRGB でないときは same_code_light で直した値)
    double gain = 1.0;             // 丸いグローの強さ (露出と、合成のときのティントで明るくなる分)
    double dirt = 0.0;             // レンズダートで足す光 (丸いグローの何倍か)
    double shift_x = 0.0, shift_y = 0.0;  // 色収差 (ずらし・平行) のずれ幅 (px)
    double shift_radial = 0.0;     // 色収差 (ずらし・放射状): 中心から 1px 離れるごとのずれ
    double source_out = 0.0;       // 光の元が元画像の外へ出る幅 (輪郭。px)
    bool source_anywhere = false;  // 光の元が余白にもある (画像ベースグローの置き換え・加算)。余白は 1.8.1 のまま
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
    IrisSettings iris;      // 絞り (mode == Iris のとき。1.5.0)
    MarginHints hints;      // 余白を決めるためだけに使う値 (1.8.2)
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
    // なめらかさ k (1.8.1)。作業空間の 1 画素はキャンバスの taps px 分もあるので、段が少なく強い筋では縁が階段に見える。
    // k > 0 なら、縮めるときの重みと拡大の補間を、箱・線形補間から 3 次 B スプラインへ k の割合だけ寄せる
    // (読む範囲は 4 画素分)。広がった分は段 0 のぼかし (GlowLayer::kernel_x) を細くして戻す。0 なら今までと同じ
    float smooth = 0.0f;
};

// cs_warp が作業空間の 1 画素で実際に読む回数 (なめらかにするときは 4 画素分)
int warp_reads(const Warp& w);

// S16: 段 0 を cs_warp で作る層で、キャンバスの範囲 r (この外は光の元が 0) から、作業空間の段 0 で
// 0 でないかもしれない範囲。cs_warp は作業空間の画素から B でキャンバスへ写し、step 間隔で warp_reads 回読むので、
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
    // 1.5.0 (絞り): いちばん外側の段の σ (作業空間の px)。R/G/B は半径倍率を掛けたもの。段数の上限 (大きさで決まる)
    double target = 0.0;
    std::array<double, 3> channel_target{0.0, 0.0, 0.0};
    int by_size = 0;
    std::array<double, 3> channel_light{0.0, 0.0, 0.0};  // 段の重みの合計 (R/G/B。ティントを掛ける前。1.10.0)
    BlurKernel kernel_x;         // 段 0 の横 (縮めた向き) のぼかし。warp.smooth > 0 のときだけ使う (1.8.1)
    bool empty() const { return weights_rgb.empty(); }
    int levels() const { return static_cast<int>(weights_rgb.size()); }
};

// 絞り (1.5.0) の計画。段 j (level) の画像を、絞りの形の光 (核) と 2 次元 FFT でたたみ込んで、段 j の足し上げの結果にする。
//   段 i の光は「大きさ ρ の絞りの形 (面積で割って光の量 1)」を、段の位置 s が i - 0.5 〜 i + 0.5 の間でなめらかに
//   重ねたもの (ρ(s) = 2 × level_sigma0 × 2^s。ガウスの σ と同じ広がり)。重ねた結果は、絞りの形の物差しで測った距離 r だけの関数
//     核(r) = Σ帯 密度 × (1 / max(ρ0, r)² - 1 / ρ1²)₊   (密度 = 帯の光の量 / (帯の幅 × π ln 4))
//   になり、段の境目で光が飛ばない。いちばん外側の段は半径の端数で帯を短くする (半径を動かしても大きさが飛ばない)。
//   物差しは、多角形 (丸みで円に近づける) を面積 π になるよう縮めたもの (どの形でも光の広がりがほぼ同じ)。
//   輪郭のくっきり (1.5.1) k: 帯ごとに、なめらかな分を (1 - k) 倍し、残り k をその帯の外側の大きさ ρ1 の平らな形 (縁がくっきり) にする
//     核(r) += Σ帯 k × 帯の光の量 / (π ρ1²)   (r < ρ1)。段ごとの光の量は変わらない (芯の光も残り、大きさの違う形が重なる)。
//     k = 0 なら 1.5.0 と同じ
//   重なりの数 N (1.10.0): 光の量は変えずに、くっきりした形を N 枚にする (steps)。大きさの並びは iris_sizes、1 枚の光の量は
//     大きさ^(2 - 減衰) に比例 (減衰 2 なら全部同じ)。なめらかな分は、隣り合う大きさの間に広げたもの (段ごとの重みに直して帯にする)。
//     段 j より小さい形は、同じ広がりのガウスの段で作る (inner)
// FFT は 2 の累乗の大きさ (品質で上限 512 / 1024)。段 j の大きさ + 核の届く範囲が入る段のうち、いちばん細かい段を選ぶ
inline constexpr int kIrisMaxBands = 16;
inline constexpr int kIrisMaxSteps = 32;         // 重なりの数の上限 (1.10.0)
inline constexpr double kIrisSuperRadius = 6.0;  // 核の中心からこの距離 (px) 未満の画素は 4x4 で平均する (シェーダと同じ)
inline constexpr double kIrisEdgeBand = 2.5;     // 輪郭のくっきり: 物差しで縁からこれ未満の画素も 4x4 で平均する (シェーダと同じ)

struct IrisBand {
    int level = 0;              // 段 i
    float rho0 = 0.0f;          // 帯の内側の絞りの大きさ (段 j の px)
    float inv_rho1_sq[3] = {};  // 帯の外側の大きさ ρ1 の 1 / ρ1² (R, G, B。外側の段は色ごとに違うことがある)
    float density[3] = {};      // 光の量 / (帯の幅 × π ln 4) × (1 - 輪郭のくっきり)
    float flat[3] = {};         // 輪郭のくっきり (1.5.1): 平らな形の値 = くっきり × 光の量 / (π ρ1²) (r < ρ1)
    float energy[3] = {};       // 帯の光の量 (= 段の重み weights_rgb)
    float pos = 0.0f;           // 段の位置 (level_pos)
};

// 数を決めて重ねる、縁のくっきりした形 1 枚 (1.10.0)。r < ρ で value を足す
struct IrisStep {
    float inv_rho_sq[3] = {};   // 大きさ ρ (段 j の px) の 1 / ρ² (R, G, B。半径の倍率・色収差で色ごとに違うことがある)
    float value[3] = {};        // 光の量 / (π ρ²)
    float energy[3] = {};       // 光の量 (FFT で作る分)
    double s[3] = {};           // 段の位置 (大きさ = 2 × level_sigma0 × 2^s)
};

struct IrisPlan {
    bool enabled = false;
    int level = 0;               // FFT をする段 j
    Size size;                   // 段 j の大きさ
    int nx = 0, ny = 0;          // FFT の大きさ (2 の累乗)
    int log2x = 0, log2y = 0;
    int extent = 0;              // 核の届く範囲 (段 j の px。この外の核は 0)
    double reach = 0.0;          // 核の届く範囲 (段 j の px。画素に切り上げる前)
    std::vector<IrisBand> bands; // 段 j 以上 (最大 kIrisMaxBands)
    std::vector<IrisStep> steps; // 数を決めて重ねる形 (1.10.0。最大 kIrisMaxSteps。自動なら空で、くっきりした形は bands の flat)
    // 段 0 〜 j - 1 (ガウスで作る段) の重み (1.10.0)。空なら GlowLayer の weights_rgb のまま
    std::vector<std::array<float, 3>> inner;
    std::array<float, 3> energy{0.0f, 0.0f, 0.0f};    // 帯の光の量の和 (核の合計をこれに合わせる)
    std::array<float, 3> mean_pos{0.0f, 0.0f, 0.0f};  // 段の位置の、光の量での平均 (色収差のずらしに使う)
    float edge = 0.0f;           // 輪郭のくっきり (1.5.1)。0 より大きいと帯の flat を使う
    // 形: 物差し r = |q| × shape_scale / b(ψ)、b(ψ) = lerp(apothem / cos ψ, 1, roundness)、
    // ψ = ((角度 - phase) を sector で割った余り) - sector / 2 (1 つ目の角が phase の向き)
    int blades = 6;
    float roundness = 0.0f;
    float sector = 0.0f;         // 2π / 羽根の数
    float apothem = 1.0f;        // cos(π / 羽根の数)
    float phase = 0.0f;          // 1 つ目の角の向き (ラジアン。y は下向き)
    float shape_scale = 1.0f;    // 1 / (面積 π にする外接円の半径)
    // 画像の形 (1.8.0): 形は表 (IrisShape)。phase = 画像の右の向き、shape_scale = 1 / いちばん遠い所
    bool image = false;
};

// 細かい段で計算する絞り (1.10.0。IrisDetail::Half / Full)。光の分け方 (段 j 以上は絞りの形、内側はガウス) も光の量も IrisPlan と同じで、
// FFT をする段だけを細かくする (段 level < j)。形の縁や画像の形の細かい模様が、縮めた画像の画素でぼけなくなる。
//  - FFT の 1 辺は kFineBlock の倍数 (kFineMaxSplit 倍まで)。1 行を split 個に分けて計算するので、groupshared の上限 (32KB) を超えない
//  - 光の元 (source) から届く所 (out) だけを計算する。核も、その組み合わせで使う所だけを入れる
//  - 縦横比を使うとき、段 0 なら作業空間ではなくキャンバスの上で計算する (canvas)。伸ばす向きに縮めないので、そこもぼけない
inline constexpr int kFineBlock = 512;
inline constexpr int kFineMaxSplit = 8;
inline constexpr double kFineMaxArea = 4096.0 * 2560.0;  // FFT の画素数の上限 (GPU のメモリのため。1 画素 16 バイトを 3 枚)
struct IrisFine {
    bool enabled = false;
    int level = 0;            // FFT をする段
    Size size;                // その段 (canvas ならキャンバス) の大きさ
    IrisPlan plan;            // 段 level の px で測り直した光 (bands・steps・energy など)
    int split_x = 0, split_y = 0;  // FFT の大きさ = split × kFineBlock (plan.nx, plan.ny)
    PixelRect source;         // 光の元が 0 でないかもしれない範囲
    PixelRect out;            // 光が届く範囲 (この外は 0)
    int left = 0, right = 0, up = 0, down = 0;  // 核を中心から何 px まで入れるか
    bool whole = true;        // 核の全部を入れた (合計を光の量に合わせ直せる)
    bool canvas = false;      // キャンバスの上で計算する (縦横比を使うとき)
    float map[4] = {1, 0, 0, 1};   // 画素のずれ → 形の物差しで測るときのずれ (行優先。canvas なら作業空間への変換 A)
    double density = 1.0;     // 核に掛ける値 (|det map|。面積が変わる分)
};

struct GlowPlan {
    Margin margin;       // オブジェクトのとき付ける余白 (px。fit_margin)
    Size canvas;         // 余白を付けた後の大きさ
    // 1.8.1 までの余白 (上下左右同じ。base_margin) と、それを付けた大きさ。余白の決め方を変えても絵が変わらないように、
    // 段数の上限・レンズダートの粒の大きさ・「全体を覆う」画像の大きさ・瞬きの模様の位置は、これを基準にする
    int base_margin = 0;
    Size base_canvas;
    QualityParams quality;
    GlowLayer main;      // 丸い (縦横比で楕円の) グロー
    GlowLayer streak;    // アナモルフィックの筋 (無効なら空)
    std::vector<GlowLayer> rays;  // 光条の線 (S10。無効なら空)
    BlurKernel kernel;   // 各段のガウス (S11)
    // 丸いグローだけ (筋・光条・「グローの入力」の表示がない)。このとき変換なしの丸いグローはキャンバスの段 0 から縮める
    bool main_only = false;
    // 丸いグローの段 0 を合成で作る (S14): 丸いグローだけ・縦横比・角度なし・開始段 0・段が kFuseMinLevels 以上
    bool fuse_level0 = false;
    IrisPlan iris;       // 絞り (1.5.0。種類が絞りで、FFT の大きさに収まるとき enabled)
    IrisDetail iris_detail = IrisDetail::Auto;  // 絞りを計算する細かさ (1.10.0。Auto でなければ make_iris_fine で細かい段の計画を作る)
};

// can_expand: オブジェクトなら true (余白を付けられる)。フィルタオブジェクトは false
GlowPlan make_glow_plan(const GlowSettings& s, Size src, bool can_expand);
// 光をすべて無くす (1.8.2)。光の強さが 0 の間 (出現 0 など)、余白と大きさはそのままで重い処理を省く
void clear_light(GlowPlan& plan);

// ---- 余白 (1.8.2。margin.cpp) ----
// 1.8.1 までは「半径 (筋・光条は長さ) × 2」を上下左右に付けていたので、
//  - 大きくて明るい画像・露出を上げたとき・減衰を弱めたとき・半径の倍率・色収差では、光が画像の端で四角く切れて見えた
//  - 横に長い筋では、光の届かない上下にも同じだけ余白が付いて重かった
// 1.8.2 は、元画像が全面白のときの光の強さを段の重みから見積もり、切れて見えるときだけ、見えなくなる所まで広げる。
// 光が届かない向きは、届く所まで狭める (左右・上下別)
inline constexpr int kMarginStep = 16;       // 1.8.1 の余白との差の刻み (px)。強さを動かしたとき毎フレーム大きさが変わらないように
inline constexpr double kMaxGrownArea = 4096.0 * 4096.0;  // 1.8.1 より広くするのはこの面積 (px) まで (GPU のメモリのため)
// base = 1.8.1 の余白での計画。full = 広げる量 100% のときの 1.8.1 の余白、amount = 広げる量 0〜1
Margin fit_margin(const GlowPlan& base, const GlowSettings& s, Size src, int full, double amount);
// 元画像の縁から x px 離れた所の光の強さ (リニア) の見積もり。axis: 0 = 左右, 1 = 上下。dirt = レンズダートを何倍で数えるか
double light_outside(const GlowPlan& plan, const GlowSettings& s, Size src, int axis, double x, double dirt = 0.0);
// sRGB で書き出したときの light と、同じ 8bit の値になる光。暗い所の値の付け方が色空間で違うため (light より大きくはしない)
double same_code_light(const ColorSpace& cs, double light);
// 合成でかけるティントで、余白の縁のような暗い光が最大で何倍になるか (glow.hlsl の cs_composite と同じ式。1 以上)
double overlay_boost(const ColorSpace& cs, const Rgb& tint, double strength);
double colorize_boost(const ColorSpace& cs, const Rgb& tint, double strength);
double softlight_boost(const ColorSpace& cs, const Rgb& tint, double strength);
// ソフトライト (1.9.0): 光 m (0〜1) に色 c を重ねる (どちらも入力の値。W3C の合成の式。glow.hlsl の soft_light と同じ)
double softlight_value(double m, double c);
// レンズダートで足す光が、余白の縁のような暗い光では丸いグローの何倍か (MarginHints::dirt)。
// 1.9.0: 汚れが出る範囲 = (光 × 2^exposure)^(1 / gamma)。gamma が 1 でないと暗い光ほど倍率が大きいので、
// 丸いグローと汚れ (模様の明るさは 0.5 とみなす) を合わせてちょうど cut になる所の倍率にする
double dirt_boost(double strength, double exposure, double gamma, double cut);

// 光芒の余白 (S13): 中心から距離 d の光は d / (1 - 長さ) まで伸びるので、元画像の角で一番遠くへ伸びる分
double shine_reach(Size src, const ShineSettings& s);       // 伸びる距離 (px、切り上げ前)
int shine_margin(Size src, const ShineSettings& s, double amount = 1.0);  // 伸びる距離 × 広げる量を切り上げた余白

// 縦横比 (0〜2) → 角度の軸方向と直角方向の広がり (大きい方が 1)
void aspect_axes(double aspect, double& kx, double& ky);

// 段の位置 position (0 = 芯, 1 = いちばん外側) の光に掛ける色 (ティントの乗算・マルチカラー)
Rgb tint_at(const TintSettings& tint, double position);

// 指数の段数 (level_weights と同じ決め方)。real = 半径から求めた実数の段数。
// fade_band = 最後の段を半径の端数で薄くしている (段数が上限に届いていない、かつ 1 段より多い)
struct ExpLevels {
    int levels = 1;
    double real = 1.0;
    bool fade_band = false;
};
ExpLevels exp_levels(double target, double sigma0, int by_size);

// 絞り (1.5.0)
int iris_fft_cap(Quality q);                                   // FFT の大きさの上限
double iris_circumradius(int blades, double roundness);        // 面積 π の形の、中心からいちばん遠い所 (≥ 1)
IrisPlan iris_form(const IrisSettings& s);                     // 形だけを決めた計画 (光は無し。表示「絞りの形」で使う。1.9.0)
double iris_view_radius(const IrisPlan& form, Size canvas);    // 表示「絞りの形」の大きさ: 形と同じ面積の円の半径 (px。形のいちばん遠い所が短い辺の 45%)
double iris_reach(const IrisSettings& s);                      // 光が届く距離 / 半径 (余白に使う)
// 重なりの数を決めたときの、形の大きさの並び (1.10.0)。値は段の位置 s (大きさ = 2 × level_sigma0 × 2^s)。小さい順で、最後が end。
// core = 倍々に並べるときの、いちばん内側の大きさ
std::vector<double> iris_sizes(double end, double core, int count, double spacing);
IrisPlan make_iris_plan(const GlowLayer& layer, const GlowSettings& s, const QualityParams& q);
// 細かい段での計画。main_rects = 丸いグローの段ごとの、光の元が 0 でないかもしれない範囲 (level_rects)、
// canvas_rect = キャンバスの px での同じ範囲。area_limit = FFT の画素数の上限。
// 今の段より細かくできないとき (元から段 0・大きすぎる) は enabled = false
IrisFine make_iris_fine(const GlowPlan& plan, const std::vector<PixelRect>& main_rects, const PixelRect& canvas_rect,
                        double area_limit = kFineMaxArea);
// 段 level の px で測り直す (段が 1 つ細かいと、長さは 2 倍)
IrisPlan rescale_iris(const IrisPlan& p, int level);
double iris_norm(const IrisPlan& p, double x, double y);       // 絞りの形の物差しで測った距離 (段 j の px)
std::array<double, 3> iris_kernel_at(const IrisPlan& p, double x, double y);   // 核の値 (1 点)
std::array<double, 3> iris_kernel_pixel(const IrisPlan& p, int dx, int dy);    // 核の画素の値 (シェーダと同じ平均)
// 画像の形 (p.image) の核の値 (1 点)。シェーダの image_kernel_at と同じ
std::array<double, 3> iris_image_kernel_at(const IrisPlan& p, const IrisShape& shape, double x, double y);
std::array<float, 3> iris_wide_scale(const IrisPlan& p, int wide_level);       // 段 wide_level 以上の光の割合

}  // namespace deepglow
