// 余白 (1.8.2。margin.cpp) のテスト
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "deepglow/glow_plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {

double area(Size s) { return static_cast<double>(s.width) * s.height; }

GlowSettings with_streak(double radius) {
    GlowSettings s;
    s.radius = radius;
    s.streak.enabled = true;
    return s;
}

// いろいろな設定 (重ならない種類の光・大きさ・強さ)
std::vector<GlowSettings> many_settings() {
    std::vector<GlowSettings> out;
    for (const double r : {1.0, 12.0, 60.0, 100.0, 333.3, 1000.0}) {
        for (const auto q : {Quality::Low, Quality::Standard, Quality::High}) {
            GlowSettings s;
            s.radius = r;
            s.quality = q;
            out.push_back(s);
            auto add = [&](auto edit) {
                GlowSettings t = s;
                edit(t);
                out.push_back(t);
            };
            add([](GlowSettings& t) { t.hints.gain = 64.0; });
            add([](GlowSettings& t) { t.falloff = 0.5; });
            add([](GlowSettings& t) { t.falloff = 5.0; });
            add([](GlowSettings& t) { t.mode = GlowMode::Gaussian; });
            add([](GlowSettings& t) { t.mode = GlowMode::Iris; });
            add([](GlowSettings& t) { t.mode = GlowMode::Iris, t.rgb_radius = {4.0, 1.0, 1.0}; });
            add([](GlowSettings& t) { t.aspect = 2.0, t.angle_deg = 30.0; });
            add([](GlowSettings& t) { t.aspect = 0.0; });
            add([](GlowSettings& t) { t.rgb_radius = {4.0, 1.0, 0.25}; });
            add([](GlowSettings& t) { t.ca_radius = 2.0; });
            add([](GlowSettings& t) { t.hints.shift_x = -200.0, t.hints.shift_y = 35.0; });
            add([](GlowSettings& t) { t.hints.shift_radial = 0.4; });
            add([](GlowSettings& t) { t.hints.dirt = 10.0; });
            add([](GlowSettings& t) { t.hints.source_out = 52.0; });
            add([](GlowSettings& t) { t.streak.enabled = true; });
            add([](GlowSettings& t) { t.streak.enabled = true, t.streak.angle_deg = 45.0, t.streak.gain = 1024.0; });
            add([](GlowSettings& t) { t.rays.enabled = true, t.rays.count = 6; });
            add([](GlowSettings& t) { t.shine.enabled = true, t.shine.length = 0.8, t.shine.cx = 300.0; });
            add([](GlowSettings& t) { t.expand_amount = 0.37, t.hints.gain = 16.0; });
        }
    }
    return out;
}
const Size kSources[] = {{1, 1}, {97, 51}, {300, 300}, {800, 150}, {1920, 1080}, {5000, 90}};

// 狭めた向きで、光が届く所まで (段の裾が 0 とみなせる所まで) あるか
bool enough(const GlowPlan& p, const GlowSettings& s, Size src, int axis, int margin) {
    return light_outside(p, s, src, axis, margin, 1.0) <= 2e-4 * std::max({1.0, s.hints.gain * (1.0 + s.hints.dirt), s.streak.gain});
}

}  // namespace

TEST_CASE("余白: 1.8.1 の余白との差は 16px の倍数で、大きさの上限を守る") {
    for (const auto& s : many_settings())
        for (const Size src : kSources) {
            const auto p = make_glow_plan(s, src, true);
            CHECK((p.margin.x - p.base_margin) % kMarginStep == 0 && (p.margin.y - p.base_margin) % kMarginStep == 0);
            CHECK(p.margin.x >= 0 && p.margin.y >= 0);
            CHECK((p.canvas == expanded_size(src, p.margin)));
            CHECK((p.base_canvas == expanded_size(src, p.base_margin)));
            CHECK(p.canvas.width <= std::max(kMaxTextureSize, p.base_canvas.width));
            CHECK(p.canvas.height <= std::max(kMaxTextureSize, p.base_canvas.height));
            // 1.8.1 より広くするのは、面積の上限まで
            CHECK(area(p.canvas) <= std::max(area(p.base_canvas), kMaxGrownArea) + 1.0);
        }
}

TEST_CASE("余白: 縁の光は、切れて見えない明るさ (面積の上限に当たったときを除く)") {
    int grown = 0, shrunk = 0;
    for (const auto& s : many_settings())
        for (const Size src : kSources) {
            if (s.expand_amount < 1.0) continue;
            const auto p = make_glow_plan(s, src, true);
            const bool limited = (src.width + 2.0 * (p.margin.x + 16)) * (src.height + 2.0 * p.margin.y) > kMaxGrownArea ||
                                 (src.width + 2.0 * p.margin.x) * (src.height + 2.0 * (p.margin.y + 16)) > kMaxGrownArea ||
                                 p.canvas.width > kMaxTextureSize - 32 || p.canvas.height > kMaxTextureSize - 32;
            for (int axis = 0; axis < 2; ++axis) {
                const int m = axis == 0 ? p.margin.x : p.margin.y;
                if (m >= p.base_margin) {
                    grown += m > p.base_margin;
                    CHECK(limited || light_outside(p, s, src, axis, m, 0.5) <= kCutLight * 1.0001);
                    // 広げすぎない: 1 段 (16px) 内側では切れて見える (絞り・光芒は届く距離で決まるので除く)
                    if (m > p.base_margin && !p.iris.enabled && !s.shine.enabled) CHECK(light_outside(p, s, src, axis, m - kMarginStep, 0.5) > kCutLight);
                } else {
                    ++shrunk;
                    CHECK(enough(p, s, src, axis, m));
                }
            }
        }
    CHECK(grown > 100 && shrunk > 100);
}

TEST_CASE("余白: 初期値では、小さい元は 1.8.1 と同じ。露出を上げる・減衰を弱めると広がる") {
    GlowSettings s;
    CHECK((make_glow_plan(s, {120, 120}, true).margin == Margin{200, 200}));
    const auto big = make_glow_plan(s, {1920, 1080}, true);
    CHECK(big.margin.x > 200 && big.margin.x <= 248);  // 大きい白い元では、1.8.1 では縁で 6/255 の光が切れていた
    CHECK(area(big.canvas) < 1.1 * area(big.base_canvas));
    s.hints.gain = 4.0;  // 露出 2
    const auto bright = make_glow_plan(s, {120, 120}, true);
    CHECK(bright.margin.x > 200 && bright.margin.x < 300);
    s.hints.gain = 1.0;
    s.falloff = 1.0;
    CHECK(make_glow_plan(s, {120, 120}, true).margin.x > 300);
}

TEST_CASE("余白: 横の筋は、光の届かない上下を狭める。段・重みは変わらない") {
    auto s = with_streak(80.0);
    s.streak.length = 6.0;
    s.streak.thickness = 0.15;
    const Size src{800, 150};
    const auto p = make_glow_plan(s, src, true);
    CHECK(p.base_margin == 960);
    CHECK(p.margin.x >= 960);
    CHECK(p.margin.y < 500);
    CHECK(area(p.canvas) < 0.6 * area(p.base_canvas));
    // 縦の筋は左右を狭める
    s.streak.angle_deg = 90.0;
    const auto v = make_glow_plan(s, {150, 800}, true);
    CHECK(v.margin.y == p.margin.x && v.margin.x == p.margin.y);
}

TEST_CASE("余白: 余白の決め方が変わっても、段の数・重み・段の位置は 1.8.1 の余白で決めたものと同じ") {
    for (const auto& s : many_settings())
        for (const Size src : kSources) {
            const auto p = make_glow_plan(s, src, true);
            // 余白を付けない元 = 1.8.1 の余白を付けた大きさの画像。段数の上限が同じになる
            GlowSettings t = s;
            const auto q = make_glow_plan(t, p.base_canvas, false);
            const auto same = [](const GlowLayer& a, const GlowLayer& b) {
                return a.weights == b.weights && a.weights_rgb == b.weights_rgb && a.level_pos == b.level_pos && a.start_level == b.start_level &&
                       a.warp.taps == b.warp.taps && a.warp.smooth == b.warp.smooth && a.warp.stretched == b.warp.stretched;
            };
            CHECK(same(p.main, q.main));
            CHECK(same(p.streak, q.streak));
            CHECK(p.rays.size() == q.rays.size());
            for (std::size_t i = 0; i < std::min(p.rays.size(), q.rays.size()); ++i) CHECK(same(p.rays[i], q.rays[i]));
            // 絞りは、余白を広くしたせいで形が粗くなったり、無くなったりしない (段 = FFT で形を作る段。小さいほど細かい)
            CHECK(p.iris.enabled || !q.iris.enabled);
            if (q.iris.enabled) CHECK(p.iris.level <= q.iris.level);
        }
}

TEST_CASE("余白: 広げる量と、余白を広げない設定") {
    GlowSettings s;
    s.falloff = 1.0;
    const Size src{120, 120};
    const int full = make_glow_plan(s, src, true).margin.x;
    CHECK(full > 200);
    int before = full;
    for (const double a : {0.999, 0.75, 0.5, 0.25, 0.01}) {
        s.expand_amount = a;
        const auto p = make_glow_plan(s, src, true);
        CHECK(p.base_margin == static_cast<int>(std::ceil(200.0 * a)));
        CHECK(p.margin.x <= before);  // 量を減らして広くなることはない
        CHECK(p.margin.x >= p.base_margin && p.margin.x <= full * a + kMarginStep + 1);
        before = p.margin.x;
    }
    s.expand_amount = 0.0;
    CHECK((make_glow_plan(s, src, true).margin == Margin{0, 0}));
    s.expand_amount = 1.0;
    s.expand = false;
    CHECK((make_glow_plan(s, src, true).margin == Margin{0, 0}));
    s.expand = true;
    CHECK((make_glow_plan(s, src, false).margin == Margin{0, 0}));
}

TEST_CASE("余白: 光の元が余白にもあるとき (画像ベースグロー) は 1.8.1 のまま") {
    auto s = with_streak(100.0);
    s.hints.gain = 100.0;
    s.hints.source_anywhere = true;
    CHECK((make_glow_plan(s, {300, 100}, true).margin == Margin{600, 600}));
}

TEST_CASE("余白: 色収差のずれ・輪郭の太さの分だけ外へ広がる") {
    GlowSettings s;
    s.radius = 30.0;
    const Size src{300, 300};
    const auto p0 = make_glow_plan(s, src, true);
    s.hints.shift_x = 200.0;
    const auto p1 = make_glow_plan(s, src, true);
    CHECK(p1.margin.x > p0.margin.x + 60 && p1.margin.x <= p0.margin.x + 200 + kMarginStep);
    CHECK(p1.margin.y == p0.margin.y);
    s.hints.shift_x = -200.0;  // 向きは問わない (R と B は逆へずれる)
    CHECK((make_glow_plan(s, src, true).margin == p1.margin));
    s.hints.shift_x = 0.0;
    s.hints.source_out = 52.0;
    CHECK(make_glow_plan(s, src, true).margin.x >= p0.margin.x + 48);
    s.hints.source_out = 0.0;
    s.hints.shift_radial = 0.5;
    CHECK(make_glow_plan(s, src, true).margin.x > p0.margin.x);
}

TEST_CASE("余白: 光芒は左右・上下それぞれ、伸びる距離まで") {
    GlowSettings s;
    s.radius = 10.0;
    s.shine.enabled = true;
    s.shine.length = 0.5;  // 中心からの距離が 2 倍になる
    const auto p = make_glow_plan(s, {800, 100}, true);
    CHECK(p.margin.x >= 400 && p.margin.x <= 400 + 2 * kMarginStep);
    CHECK(p.margin.y >= 50 && p.margin.y <= 50 + 2 * kMarginStep);
    CHECK(p.base_margin >= 400);
}

TEST_CASE("余白: おかしな値でも壊れない") {
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    for (const double bad : {nan, inf, -inf, -1.0, 1e300}) {
        GlowSettings s = with_streak(50.0);
        s.shine.enabled = true;
        s.rays.enabled = true;
        s.hints = {bad, bad, bad, bad, bad, bad, bad, false};
        s.streak.gain = s.rays.gain = bad;
        const auto p = make_glow_plan(s, {300, 100}, true);
        CHECK(p.margin.x >= 0 && p.margin.y >= 0);
        CHECK(p.canvas.width <= kMaxTextureSize && p.canvas.height <= kMaxTextureSize);
    }
    CHECK((make_glow_plan(GlowSettings{}, {0, 0}, true).margin == Margin{0, 0}));
}

TEST_CASE("光を無くす: 余白と大きさはそのまま (1.8.2)") {
    auto s = with_streak(80.0);
    s.rays.enabled = true;
    auto p = make_glow_plan(s, {300, 100}, true);
    const auto before = p;
    clear_light(p);
    CHECK(p.main.empty() && p.streak.empty() && p.rays.empty() && !p.iris.enabled && !p.fuse_level0 && !p.main_only);
    CHECK((p.margin == before.margin && p.canvas == before.canvas && p.base_canvas == before.base_canvas));
}

TEST_CASE("余白の判定に使う光: 色空間とティント (1.8.2)") {
    const ColorSpace srgb;
    CHECK(same_code_light(srgb, kCutLight) == kCutLight);
    // べき (γ 2.4) は暗い所の値が大きいので、同じ 8bit の値になる光はずっと小さい
    const auto rec709 = make_color_space(InputSpace::Rec709, WorkSpace::SameAsInput);
    const double g = same_code_light(rec709, kCutLight);
    CHECK(g < kCutLight / 20.0);
    CHECK(std::fabs(cs_encode(rec709, g) - cs_encode(srgb, kCutLight)) < 1e-9);
    // リニアの値のままの色空間では、そのまま比べる
    CHECK(same_code_light(make_color_space(InputSpace::LinearSrgb, WorkSpace::SameAsInput), kCutLight) == kCutLight);

    const Rgb white{1, 1, 1}, black{0, 0, 0}, blue{0, 0, 1};
    CHECK(std::fabs(overlay_boost(srgb, white, 1.0) - 2.0) < 1e-6);
    CHECK(overlay_boost(srgb, white, 0.0) == 1.0);
    CHECK(overlay_boost(srgb, black, 1.0) == 1.0);
    CHECK(std::fabs(colorize_boost(srgb, blue, 1.0) - 1.0 / 0.0722) < 1e-9);
    CHECK(std::fabs(colorize_boost(srgb, white, 1.0) - 1.0) < 1e-9);
    CHECK(colorize_boost(srgb, black, 1.0) == 1.0);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(std::isfinite(overlay_boost(srgb, {nan, nan, nan}, nan)) && std::isfinite(colorize_boost(srgb, {nan, 0, 0}, nan)));
}

TEST_CASE("余白の判定に使う光: ソフトライト (1.9.0)") {
    // 灰色 (0.5) は変えない、黒は暗く、白は明るくする。0〜1 からはみ出さず、光が強いほど強い
    for (double m = 0.0; m <= 1.0; m += 1.0 / 64) {
        CHECK(std::fabs(softlight_value(m, 0.5) - m) < 1e-12);
        CHECK(softlight_value(m, 0.0) <= m && softlight_value(m, 1.0) >= m);
        for (double c : {0.0, 0.2, 0.5, 0.7, 1.0}) {
            const double v = softlight_value(m, c);
            CHECK(v >= 0.0 && v <= 1.0);
            CHECK(softlight_value(std::min(m + 1.0 / 64, 1.0), c) >= v);
        }
    }
    const ColorSpace srgb;
    const Rgb white{1, 1, 1}, black{0, 0, 0};
    const double k = softlight_boost(srgb, white, 1.0);
    CHECK(k > 3.5 && k <= 4.5);
    CHECK(softlight_boost(srgb, white, 0.0) == 1.0);
    CHECK(softlight_boost(srgb, black, 1.0) == 1.0);
    CHECK(std::isfinite(softlight_boost(srgb, {std::nan(""), 0, 0}, std::nan(""))));
}

TEST_CASE("余白の判定に使う光: レンズダートの範囲の露出とガンマ (1.9.0)") {
    // 初期値は強さそのもの (1.8.2 と同じ)
    CHECK(dirt_boost(1.0, 0.0, 1.0, kCutLight) == 1.0);
    CHECK(dirt_boost(3.5, 0.0, 1.0, kCutLight) == 3.5);
    CHECK(dirt_boost(1.0, 2.0, 1.0, kCutLight) == 4.0);
    CHECK(dirt_boost(0.0, 5.0, 3.0, kCutLight) == 0.0);
    // ガンマを変えたとき: ちょうど cut になる光 L で、丸いグロー + 汚れ (模様 0.5) = cut
    for (double s : {0.3, 1.0, 10.0})
        for (double e : {-3.0, 0.0, 4.0})
            for (double g : {0.2, 0.7, 1.5, 5.0}) {
                const double b = dirt_boost(s, e, g, kCutLight);
                CHECK(b >= 0.0 && std::isfinite(b));
                const double l = kCutLight / (1.0 + 0.5 * b);
                const double total = l + 0.5 * s * std::pow(l * std::exp2(e), 1.0 / g);
                CHECK(std::fabs(total / kCutLight - 1.0) < 1e-6);
            }
    // ガンマ 1 の近くで飛ばない
    CHECK(std::fabs(dirt_boost(2.0, 1.0, 1.0001, kCutLight) - 4.0) < 0.02);
    CHECK(std::isfinite(dirt_boost(std::nan(""), std::nan(""), std::nan(""), kCutLight)));
}
