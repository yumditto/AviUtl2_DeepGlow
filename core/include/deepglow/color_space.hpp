#pragma once
// 色空間 (S11): 入力 (本体の画像の値の意味) と、光を計算する色空間。
//   本体の値 → 転送関数でリニア → (原色の変換) → 計算の RGB。出力は逆の順で入力の色空間に戻す。
//   シェーダの cs_p / cs_to / cs_from / luma_in / luma_w と同じ値を作る。
#include "deepglow/color.hpp"

namespace deepglow {

enum class InputSpace { Srgb = 0, Rec709 = 1, DisplayP3 = 2, Rec2020 = 3, LinearSrgb = 4, Raw = 5, Gamma = 6 };
enum class WorkSpace { SameAsInput = 0, Rec2020 = 1, AcesCg = 2 };

struct ColorSpace {
    int transfer = 0;       // 0 = sRGB, 1 = べき (gamma), 2 = そのまま
    double gamma = 2.4;
    bool matrix = false;    // 原色の変換をするか
    double to[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};    // 入力のリニア → 計算 (行)
    double from[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // 計算 → 入力のリニア
    double luma_in[3] = {0.2126, 0.7152, 0.0722};  // 入力の RGB の輝度の係数
    double luma_w[3] = {0.2126, 0.7152, 0.0722};   // 計算の RGB の輝度の係数
};

// gamma: 入力が Gamma (値 = リニアの 1 / gamma 乗。原色は sRGB。1.9.0) のときだけ使う
inline constexpr double kMinGamma = 1.0, kMaxGamma = 4.0;
ColorSpace make_color_space(InputSpace in, WorkSpace work, double gamma = 2.2);

double cs_decode(const ColorSpace& cs, double v);  // 入力の値 → 入力のリニア (負は 0)
double cs_encode(const ColorSpace& cs, double v);  // 入力のリニア → 入力の値
Rgb cs_to_work(const ColorSpace& cs, const Rgb& linear_in);
Rgb cs_from_work(const ColorSpace& cs, const Rgb& work);
// 設定の色 (8bit、入力の色空間の値として扱う) → 計算のリニア
Rgb cs_color8(const ColorSpace& cs, unsigned char r, unsigned char g, unsigned char b);

}  // namespace deepglow
