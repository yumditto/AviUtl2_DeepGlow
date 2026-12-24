#include <cmath>

#include "deepglow/effects.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }
}  // namespace

TEST_CASE("flicker: なし・強さ 0 は 1、同じ時刻は同じ値、範囲は 1 - 強さ 〜 1") {
    CHECK(flicker_gain(FlickerType::None, 0.5, 8, 0, 1.0) == 1.0);
    CHECK(flicker_gain(FlickerType::Smooth, 0.0, 8, 0, 1.0) == 1.0);
    for (auto type : {FlickerType::Smooth, FlickerType::Blink}) {
        double lo = 1.0, hi = 0.0;
        for (int i = 0; i < 2000; ++i) {
            const double t = i / 60.0;
            const double g = flicker_gain(type, 0.5, 8, 3, t);
            CHECK(g >= 0.5 - 1e-9 && g <= 1.0 + 1e-9);
            CHECK(g == flicker_gain(type, 0.5, 8, 3, t));
            lo = std::min(lo, g);
            hi = std::max(hi, g);
        }
        CHECK(hi - lo > 0.1);  // ちゃんと揺れる
    }
    // シードで揺れ方が変わる
    CHECK(flicker_gain(FlickerType::Smooth, 0.5, 8, 1, 0.37) != flicker_gain(FlickerType::Smooth, 0.5, 8, 2, 0.37));
}

TEST_CASE("flicker: 1.4.0 と同じ値 (疑似 GPU で 1.4.0 を動かして記録した値)") {
    CHECK(near(flicker_gain(FlickerType::Smooth, 0.5, 8, 3, 2.5), 0.84897, 1e-5));
    CHECK(near(flicker_gain(FlickerType::Smooth, 0.5, 8, 1003, 2.5), 0.76882, 1e-5));
    CHECK(near(flicker_gain(FlickerType::Smooth, 0.5, 8, 2003, 2.5), 0.67571, 1e-5));
    CHECK(near(flicker_gain(FlickerType::Smooth, 0.5, 8, 3003, 2.5), 0.79606, 1e-5));
}

TEST_CASE("flicker: 点滅はほとんどの時間明るく、ときどき大きく暗くなる") {
    int dark = 0;
    const int n = 6000;
    for (int i = 0; i < n; ++i)
        if (flicker_gain(FlickerType::Blink, 1.0, 8, 0, i / 60.0) < 0.5) ++dark;
    CHECK(dark > n / 20 && dark < n / 3);
}

TEST_CASE("position_mask: 円形の中は 1、外は 1 - 強さ、反転で逆") {
    PositionMask m;
    m.shape = MaskShape::Circle;
    m.cx = 500;
    m.cy = 500;
    m.half_w = m.half_h = 100;
    m.blur = 10;
    m.strength = 1.0;
    CHECK(near(position_mask_value(m, 499.5, 499.5), 1.0));
    CHECK(near(position_mask_value(m, 800, 500), 0.0));
    m.strength = 0.5;
    CHECK(near(position_mask_value(m, 800, 500), 0.5));
    m.invert = true;
    CHECK(near(position_mask_value(m, 499.5, 499.5), 0.5));
    CHECK(near(position_mask_value(m, 800, 500), 1.0));
}

TEST_CASE("position_mask: 線形は角度の向きへ弱まる (角度 0 で右)、長方形は回る") {
    PositionMask m;
    m.shape = MaskShape::Linear;
    m.cx = m.cy = 0;
    m.blur = 10;
    CHECK(near(position_mask_value(m, -100, 0), 1.0));
    CHECK(near(position_mask_value(m, 100, 0), 0.0));
    m.angle_deg = 90;  // 下が弱い
    CHECK(near(position_mask_value(m, 0, 100), 0.0, 1e-6));
    CHECK(near(position_mask_value(m, 100, -100), 1.0, 1e-6));
    m.shape = MaskShape::Rect;
    m.angle_deg = 45;
    m.half_w = m.half_h = 50;
    m.blur = 1;
    CHECK(near(position_mask_value(m, 60, -0.5), 1.0));  // 45° 回すと角が x 軸上の 70.7 に来る
    CHECK(position_mask_value(m, 70, 70) < 0.01);
}

TEST_CASE("reveal: 100% は設定のまま、0% は 1 + しきい値の幅で光らない、途中は単調 (1.4.0 と同じ値)") {
    auto r = reveal(1.0, 0.3, 0.25);
    CHECK(near(r.threshold, 0.3) && near(r.gain, 1.0));
    r = reveal(0.0, 0.3, 0.25);
    CHECK(near(r.threshold, 1.25) && near(r.gain, 0.0));
    r = reveal(0.5, 0.3, 0.25);  // 1.4.0: しきい値 0.775、倍率 0.25
    CHECK(near(r.threshold, 0.775) && near(r.gain, 0.25));
    r = reveal(0.25, 1.0, 0.25);  // 1.4.0: 1.21094
    CHECK(near(r.threshold, 1.2109375));
    CHECK(near(reveal(0.0, 0.0, 0.81).threshold, 1.81));
    double prev_g = -1, prev_t = 2;
    for (int i = 0; i <= 20; ++i) {
        const auto x = reveal(i / 20.0, 0.1, 0.25);
        CHECK(x.gain >= prev_g && x.threshold <= prev_t);
        prev_g = x.gain;
        prev_t = x.threshold;
    }
}

TEST_CASE("shine_passes: 全体で 1 / (1 - 長さ) まで伸びる") {
    const auto p = shine_passes(0.5, 2.0);
    double total = 0.0;
    for (const auto& s : p) total += s.step * (kShineTaps - 1);
    CHECK(near(std::exp(total), std::exp2(511.0 / 512.0), 1e-5));  // 1.4.0 と同じく taps^3 で割る (端の 1 歩ぶん短い)
    CHECK(near(p[0].step, std::log(2.0) / 512.0, 1e-9));
    CHECK(near(p[0].decay, 2.0 / 512.0, 1e-9));
    CHECK(near(p[1].step, p[0].step * kShineTaps, 1e-9));
    const auto z = shine_passes(0.0, 2.0);
    CHECK(z[0].step == 0.0f);
}

TEST_CASE("shine_axis: 余白が変わっても、元画像に対する画素の位置は同じ (1.8.2)") {
    for (const int div : {2, 4}) {
        for (const int base : {1, 3, 64, 97, 133, 146, 1920, 1921}) {
            const auto b = shine_axis(base, base, div);
            CHECK(b.size == (base + div - 1) / div && b.origin == 0.0);  // 余白が同じなら 1.8.1 と同じ並び
            CHECK(static_cast<float>(b.size * b.pitch) == static_cast<float>(base));
            for (int grow = -64; grow <= 160; grow += 16) {
                const int canvas = base + 2 * grow;
                if (canvas <= 0) continue;
                const auto a = shine_axis(canvas, base, div);
                CHECK(a.pitch == b.pitch && a.origin <= 0.0 && a.origin > -a.pitch);
                // 画素 k の中心 (base のキャンバスでの位置) が、base の並びのどれかの画素の中心
                const double k = (0.5 * a.pitch + a.origin - grow) / b.pitch - 0.5;
                CHECK(near(k, std::round(k), 1e-6));
                // キャンバスをちょうど覆う
                CHECK(a.origin + a.size * a.pitch >= canvas - 1e-6 && a.origin + (a.size - 1) * a.pitch < canvas);
            }
        }
    }
    CHECK(shine_axis(0, 0, 0).size == 1);
}
