#include <cmath>

#include "deepglow/color.hpp"
#include "deepglow/glow_plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
GlowSettings base(double radius) {
    GlowSettings s;
    s.radius = radius;
    return s;
}
double channel_sum(const GlowLayer& l, int c) {
    double s = 0.0;
    for (const auto& w : l.weights_rgb) s += w[static_cast<std::size_t>(c)];
    return s;
}
}  // namespace

TEST_CASE("color: sRGB → リニア") {
    CHECK(near(srgb_to_linear(0.0), 0.0));
    CHECK(near(srgb_to_linear(1.0), 1.0));
    CHECK(near(srgb_to_linear(128.0 / 255.0), 0.2158, 1e-3));
    CHECK(near(srgb_to_linear(-1.0), 0.0));
}

TEST_CASE("color: グラデーションは位置で補間 (順不同でよい)") {
    std::vector<GradientStop> g = {{1.0, {0.0, 0.0, 1.0}}, {0.0, {1.0, 0.0, 0.0}}};
    const Rgb m = sample_gradient(g, 0.25);
    CHECK(near(m.r, 0.75) && near(m.b, 0.25));
    CHECK(near(sample_gradient(g, -1.0).r, 1.0));
    CHECK(near(sample_gradient(g, 2.0).b, 1.0));
    CHECK(near(sample_gradient({}, 0.5).g, 1.0));  // 空なら白
}

TEST_CASE("color: 半径倍率 1 なら R/G/B の重みは同じ") {
    const auto p = make_glow_plan(base(100.0), {300, 100}, true);
    CHECK(p.main.weights_rgb.size() == p.main.weights.size());
    for (std::size_t i = 0; i < p.main.weights.size(); ++i) {
        CHECK(near(p.main.weights_rgb[i][0], p.main.weights[i]));
        CHECK(near(p.main.weights_rgb[i][2], p.main.weights[i]));
    }
}

TEST_CASE("color: 半径倍率で、その色の光だけ外側まで届く") {
    auto s = base(100.0);
    s.rgb_radius = {2.0, 1.0, 0.5};
    const auto p = make_glow_plan(s, {1920, 1080}, false);
    // R は 1 段多く、B は 1 段少ない
    CHECK(p.main.weights_rgb.size() == p.main.weights.size() + 1);
    CHECK(p.main.weights_rgb.back()[0] > 0.0f);
    CHECK(p.main.weights_rgb.back()[1] == 0.0f);
    CHECK(channel_sum(p.main, 0) > channel_sum(p.main, 1));
    CHECK(channel_sum(p.main, 2) < channel_sum(p.main, 1));
    // 作業空間は段数 (多い方) に揃えてある
    const int align = 1 << (static_cast<int>(p.main.weights_rgb.size()) - 1);
    CHECK(p.main.warp.work.width % align == 0);
}

TEST_CASE("color: ティント 乗算は全段に同じ色、強さ 0 なら色なし") {
    auto s = base(100.0);
    s.tint.mode = TintMode::Multiply;
    s.tint.color = {1.0, 0.5, 0.0};
    auto p = make_glow_plan(s, {300, 100}, true);
    for (std::size_t i = 0; i < p.main.weights.size(); ++i) {
        CHECK(near(p.main.weights_rgb[i][1], p.main.weights[i] * 0.5));
        CHECK(near(p.main.weights_rgb[i][2], 0.0));
    }
    s.tint.strength = 0.0;
    p = make_glow_plan(s, {300, 100}, true);
    CHECK(near(p.main.weights_rgb[0][2], p.main.weights[0]));
}

TEST_CASE("color: マルチカラーは芯 = 位置 0、外側 = 位置 1 の色") {
    auto s = base(160.0);  // ちょうど 7 段 (段 0〜6、最後の段の位置 = 1)
    s.tint.mode = TintMode::Multicolor;
    s.tint.gradient = {{0.0, {1.0, 1.0, 1.0}}, {1.0, {1.0, 0.0, 0.0}}};
    const auto p = make_glow_plan(s, {1920, 1080}, false);
    const auto& w = p.main.weights_rgb;
    CHECK(w.size() == 7);
    CHECK(near(w[0][1], p.main.weights[0]));  // 芯は白
    CHECK(near(w[6][1], 0.0, 1e-5));          // 外側は赤 (G = 0)
    CHECK(near(w[6][0], p.main.weights[6]));
    CHECK(w[3][1] > 0.0f && w[3][1] < p.main.weights[3]);
}

TEST_CASE("color: オーバーレイ・カラー化は重みを変えない (合成でかける)") {
    auto s = base(100.0);
    s.tint.mode = TintMode::Overlay;
    s.tint.color = {1.0, 0.0, 0.0};
    const auto p = make_glow_plan(s, {300, 100}, true);
    CHECK(near(p.main.weights_rgb[0][1], p.main.weights[0]));
}

TEST_CASE("color: 色収差 (半径) は R を外へ、B を内へ。0 なら変化なし") {
    auto s = base(100.0);
    const auto a = make_glow_plan(s, {1920, 1080}, false);
    s.ca_radius = 0.0;
    CHECK(make_glow_plan(s, {1920, 1080}, false).main.weights_rgb.size() == a.main.weights_rgb.size());
    s.ca_radius = 1.0;  // R 2 倍、B 1/2 倍
    const auto b = make_glow_plan(s, {1920, 1080}, false);
    CHECK(channel_sum(b.main, 0) > channel_sum(b.main, 1));
    CHECK(channel_sum(b.main, 2) < channel_sum(b.main, 1));
    // 段 0 (光の芯) は全色同じ → 元の文字の縁に色ずれが出ない
    CHECK(near(b.main.weights_rgb[0][0], b.main.weights_rgb[0][2]));
    // R/G/B の半径倍率と掛け合わさる
    s.rgb_radius = {0.5, 1.0, 2.0};
    const auto c = make_glow_plan(s, {1920, 1080}, false);
    CHECK(near(channel_sum(c.main, 0), channel_sum(c.main, 1), 1e-4));
    CHECK(near(channel_sum(c.main, 2), channel_sum(c.main, 1), 1e-4));
}

TEST_CASE("color: 段の位置は芯 0 → 外側 1、半径を動かしてもなめらか") {
    auto s = base(160.0);  // ちょうど 7 段
    auto p = make_glow_plan(s, {1920, 1080}, false);
    CHECK(p.main.level_pos.size() == p.main.weights_rgb.size());
    CHECK(near(p.main.level_pos.front(), 0.0));
    CHECK(near(p.main.level_pos.back(), 1.0));
    // 半径を 1% 動かしても、段 3 の位置は少ししか変わらない
    const float before = p.main.level_pos[3];
    s.radius = 161.6;
    p = make_glow_plan(s, {1920, 1080}, false);
    CHECK(std::fabs(p.main.level_pos[3] - before) < 0.01f);
}
