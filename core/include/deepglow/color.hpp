#pragma once
// 色の小道具 (S5): sRGB ⇔ リニア、グラデーション (位置付きの色の並び) の補間
#include <vector>

namespace deepglow {

struct Rgb {
    double r = 0.0, g = 0.0, b = 0.0;
};

double srgb_to_linear(double v);  // 0〜1 の sRGB の値 → リニア (1 を超える値も同じ式で延ばす)
Rgb srgb8_to_linear(unsigned char r, unsigned char g, unsigned char b);

struct GradientStop {
    double position = 0.0;  // 0〜1
    Rgb color;              // リニア
};

// 位置 t (0〜1) の色。止め位置は順不同でよい (位置で並べ直して使う)。空なら白、1 つならその色。
// 補間はリニアの値で行う (光を混ぜるのと同じ)
Rgb sample_gradient(std::vector<GradientStop> stops, double t);

}  // namespace deepglow
