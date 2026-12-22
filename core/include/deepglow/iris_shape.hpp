#pragma once
// 絞りの形を画像から作る (1.8.0)。ハート・星・輪など、画像の形をした光 (核) のための表を CPU で 1 回だけ作り、
// GPU (iris.hlsl の cs_iris_kernel_image) は表を引くだけにする。
//
// 考え方: 絞りの光は、大きさ ρ の形 S(q / ρ) を ρ0〜ρ1 で重ねたもの (IrisPlan の帯)。形の中の濃さ S を極座標
// (角度 θ、中心からの距離 t) で持ち、中心から T までの平均
//     m(θ, T) = 1/T² ∫[0, T] 2 S(θ, t) t dt        (中が詰まった形なら、縁まで 1、外は 縁² / T²)
// を用意すると、重ねた光は 密度 × (m(θ, r/ρ0) / ρ0² - m(θ, r/ρ1) / ρ1²) になる (多角形の
// 1 / max(ρ0, r)² - 1 / ρ1² と同じ式を、穴のある形・縁のぼけた形・飛び飛びの形にも使えるようにしたもの)。
#include <cstdint>
#include <functional>
#include <vector>

namespace deepglow {

inline constexpr int kIrisShapeAngles = 1024;       // 角度の分け方 (表の幅は、端をつなぐ 1 列を足して +1)
inline constexpr int kIrisShapeRadii = 512;         // 中心 (0) 〜 いちばん遠い所 (1) の分け方
inline constexpr double kIrisShapeMaxReach = 2.0;   // いちばん遠い所 / 同じ面積の円の半径 の上限。細い形はこれに収まるよう縮める
inline constexpr int kIrisMaskSize = 512;           // 形を取り出すときの、形の長い辺の目安 (px)

// 画像から取り出した形の濃さ (0〜1)
struct IrisMask {
    int width = 0, height = 0;
    std::vector<float> value;
    bool empty() const { return value.empty(); }
};

// 画像 (rgba、乗算済みα、行ごとに読む) から形を取り出す。
//   透けている所がある画像: 不透明度が形
//   透けていない画像      : ふちの色 (背景) と違う所が形 (白地に黒・黒地に白・白地に赤のどれでもよい)
// 形が見つからなければ empty
IrisMask iris_mask_from_image(int width, int height, const std::function<void(int y, float* rgba)>& read_row);

// 形を、重心を中心にした極座標に直したもの。長さの単位は「形と同じ面積の円の半径」
struct IrisPolar {
    std::vector<float> value;  // [角度 (kIrisShapeAngles)][距離]。距離 k は (k + 0.5) / steps × span
    std::vector<float> outer;  // 角度ごとの、いちばん外の縁 (濃さ 0.5) までの距離。無ければ 0
    std::vector<float> tip;    // 角度ごとの、濃さが 0 になる所までの距離 (縁のぼけまで含む)。何も無ければ 0
    int steps = 0;
    double span = 0.0;         // いちばん遠い所 (far は windows.h のマクロなので使わない)
    bool empty() const { return value.empty(); }
};
IrisPolar iris_polar(const IrisMask& mask);

// GPU に渡す表。幅 kIrisShapeAngles + 1、高さ kIrisShapeRadii、R16G16_UNORM (m, S)
struct IrisShape {
    std::vector<std::uint16_t> table;
    double reach = 0.0;  // いちばん遠い所 (表の下の端) / 同じ面積の円の半径。kIrisShapeMaxReach まで
    bool empty() const { return table.empty(); }
};
// roundness 0〜1: 縁を円に近づけ、穴を埋める (多角形の丸みと同じ。1 = 円)
IrisShape make_iris_shape(const IrisPolar& polar, double roundness);

// 表を引く (シェーダと同じ線形補間)。turn = 角度 / 2π (0〜1、右が 0、時計回り)、v = 距離 / いちばん遠い所
struct IrisShapeSample {
    double mean = 0.0;   // m
    double value = 0.0;  // S
};
IrisShapeSample iris_shape_at(const IrisShape& shape, double turn, double v);

}  // namespace deepglow
