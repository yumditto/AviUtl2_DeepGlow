#pragma once
// 時間・位置で光を変える小さな計算 (S10 ちらつき・位置マスク、S13 出現・光芒)。シェーダと同じ式はここでテストする
#include <array>

namespace deepglow {

// ちらつき (S10): 時刻 t (秒) での光の倍率 (1 - 強さ 〜 1)。同じ時刻なら必ず同じ値
enum class FlickerType { None = 0, Smooth = 1, Blink = 2 };
double flicker_gain(FlickerType type, double strength, double speed, double seed, double t);

// 位置マスク (S10): glow.hlsl の position_mask と同じ式。キャンバスの画素 (x, y) での倍率 (1 - 強さ 〜 1)
enum class MaskShape { None = 0, Linear = 1, Circle = 2, Rect = 3 };
struct PositionMask {
    MaskShape shape = MaskShape::None;
    double cx = 0.0, cy = 0.0;      // 中心 (キャンバスの px)
    double angle_deg = 0.0;
    double half_w = 200.0, half_h = 200.0;
    double blur = 100.0;            // 境目のぼかしの幅 (px)
    double strength = 1.0;          // 0〜1
    bool invert = false;
};
double position_mask_value(const PositionMask& m, double x, double y);

// 出現 (S13): 0〜1。下げるとしきい値を上げながら光を弱める (0 で光らない)
struct Reveal {
    double threshold = 0.0;  // 使うしきい値
    double gain = 1.0;       // 光に掛ける倍率
};
// 出現 0 のしきい値は 1 + しきい値の幅 (どの色も光らない)。途中は smoothstep で上げ、光は出現の 2 乗を掛ける
Reveal reveal(double amount, double threshold, double softness);

// 光芒 (S13): 放射状のぼかし 3 回分の歩み。1 回目は 1 タップ step、2 回目は step × taps、3 回目は step × taps^2 ずつ縮める。
// 全部で中心から距離 d の光が d / (1 - 長さ) まで伸び、先へ行くほど e^(-減衰 × 伸びた割合) で暗くなる
inline constexpr int kShineTaps = 8;
inline constexpr int kShinePasses = 3;
struct ShinePass {
    float step = 0.0f;   // 1 タップごとの log の歩み
    float decay = 0.0f;  // 1 タップごとの重みの減り方
};
std::array<ShinePass, kShinePasses> shine_passes(double length, double decay);
// 光芒を計算する縮めた画像の、1 軸分の画素の並び (1.8.2): 画素 k の中心 = キャンバスの (k + 0.5) × pitch + origin [px]。
// 余白が 1.8.1 のもの (base_canvas) と違っても、元画像に対する画素の位置は同じにする。
// (余白は露出などでも変わるので、位置が変わると、強い光芒では余白が変わったコマで絵がわずかに動いて見える)
struct ShineAxis {
    int size = 1;         // 画素の数 (キャンバスを覆う)
    double pitch = 1.0;   // 1 画素の幅 (キャンバスの px)
    double origin = 0.0;  // 画像の左端 (キャンバスの px)。-pitch より大きく 0 以下
};
ShineAxis shine_axis(int canvas, int base_canvas, int div);

}  // namespace deepglow
