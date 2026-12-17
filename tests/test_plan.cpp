#include <cmath>

#include "deepglow/plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

TEST_CASE("expanded_size: 上下左右に余白を足す") {
    CHECK((expanded_size({100, 50}, 10) == Size{120, 70}));
    CHECK((expanded_size({100, 50}, 0) == Size{100, 50}));
    CHECK((expanded_size({100, 50}, -5) == Size{100, 50}));
}

TEST_CASE("clamp_margin: 広げた後が上限を超えない") {
    CHECK(clamp_margin(64, {1920, 1080}) == 64);
    CHECK(clamp_margin(10000, {1920, 1080}) == (kMaxTextureSize - 1920) / 2);
    CHECK(expanded_size({1920, 1080}, clamp_margin(10000, {1920, 1080})).width <= kMaxTextureSize);
    CHECK(clamp_margin(64, {kMaxTextureSize, 10}) == 0);
    CHECK(clamp_margin(0, {100, 100}) == 0);
    CHECK(clamp_margin(64, {0, 100}) == 0);
}

TEST_CASE("glow_margin: 半径 × 係数を切り上げ、上限で丸める") {
    CHECK(glow_margin(0.0, {100, 100}) == 0);
    CHECK(glow_margin(10.2, {100, 100}) == 11);
    CHECK(glow_margin(10.0, {100, 100}, 2.0) == 20);
    CHECK(glow_margin(1e9, {100, 100}) == (kMaxTextureSize - 100) / 2);
}

TEST_CASE("pyramid_levels: 最後の段のぼけ幅が半径に届く") {
    CHECK(pyramid_levels(0.5, {1920, 1080}) == 1);
    CHECK(pyramid_levels(2.0, {1920, 1080}) == 2);    // σ 1,2
    CHECK(pyramid_levels(100.0, {1920, 1080}) == 8);  // 2^7 = 128 >= 100
    CHECK(pyramid_levels(128.0, {1920, 1080}) == 8);
}

TEST_CASE("pyramid_levels: 小さい画像では段数を減らす") {
    // 短い辺 16px → 16,8,4,2 の 4 段まで
    CHECK(pyramid_levels(1000.0, {1920, 16}) == 4);
    CHECK(pyramid_levels(1000.0, {1, 1}) == 1);
    CHECK(pyramid_levels(1e9, {65536, 65536}) == kMaxLevels);
}

TEST_CASE("pyramid_sizes: 1/2 ずつ、端数は切り上げ") {
    const auto s = pyramid_sizes({295, 134}, 4);
    CHECK(s.size() == 4);
    CHECK((s[0] == Size{295, 134}));
    CHECK((s[1] == Size{148, 67}));
    CHECK((s[2] == Size{74, 34}));
    CHECK((s[3] == Size{37, 17}));
    const auto t = pyramid_sizes({3, 1}, 4);
    CHECK((t[1] == Size{2, 1}));
    CHECK((t[3] == Size{1, 1}));
    CHECK(pyramid_sizes({0, 10}, 3).empty());
    CHECK(pyramid_sizes({10, 10}, 100).size() == static_cast<std::size_t>(kMaxLevels));
}

TEST_CASE("make_pyramid: 中心がどの段でも同じ位置に重なる、余白は 1px 以下 (S8)") {
    for (int w : {701, 702, 5133}) {
        const auto p = make_pyramid({w, 501}, w * 0.5, 250.5, 8);
        CHECK(p.size.size() == 8);
        for (std::size_t i = 1; i < p.size.size(); ++i) {
            // 段 i の画素 k は段 i-1 の画素 2k + o に対応: 中心は (c - o) / 2
            CHECK(std::fabs(p.cx[i] - (p.cx[i - 1] - p.ox[i]) * 0.5) < 1e-9);
            CHECK(p.ox[i] == 0 || p.ox[i] == -1);
            // 段 i-1 を覆う (2 × 大きさ + o >= 前の段)
            CHECK(2 * p.size[i].width + p.ox[i] >= p.size[i - 1].width);
            CHECK(2 * p.size[i].width + p.ox[i] <= p.size[i - 1].width + 2);
        }
    }
    // 偶数の大きさで中心が境目なら、どの段も中心は整数 (境目)
    const auto e = make_pyramid({1024, 512}, 512, 256, 6);
    for (double c : e.cx) CHECK(c == std::floor(c));
}

TEST_CASE("make_pyramid: 1.4.0 と同じ o (中心を四捨五入した整数の偶奇) と大きさ") {
    // 1.4.0: キャンバス 402x403 → 段 0 は 402x404、中心 (201, 201.5)
    const auto p = make_pyramid({402, 404}, 201.0, 201.5, 7);
    const int ox[] = {0, -1, -1, -1, 0, -1, -1}, oy[] = {0, 0, -1, -1, 0, -1, -1};
    const int hs[] = {404, 202, 102, 52, 26, 14, 8};
    for (int i = 0; i < 7; ++i) {
        CHECK(p.ox[static_cast<size_t>(i)] == ox[i]);
        CHECK(p.oy[static_cast<size_t>(i)] == oy[i]);
        CHECK(p.size[static_cast<size_t>(i)].height == hs[i]);
    }
    CHECK((even_size({401, 3}) == Size{402, 4}));
}

TEST_CASE("level_uv_map: 段 0 の中心は各段の中心へ") {
    const auto p = make_pyramid({701, 501}, 350.5, 250.5, 6);
    for (int l = 0; l < 6; ++l) {
        float s[4];
        level_uv_map(p, l, s);
        const double u = 350.5 * s[0] + s[2];
        CHECK(std::fabs(u * p.size[static_cast<std::size_t>(l)].width - p.cx[static_cast<std::size_t>(l)]) < 1e-3);
    }
}

TEST_CASE("dispatch_count: 切り上げ") {
    CHECK(dispatch_count(1920, 8) == 240);
    CHECK(dispatch_count(295, 8) == 37);
    CHECK(dispatch_count(0, 8) == 0);
    CHECK(dispatch_count(1, 8) == 1);
}

// S16: 光の元が 0 でない範囲。cs_down・blur_tex が読む画素を 1 次元で数え直し、範囲がそれを必ず含むか確かめる
namespace {
// 1 次元の「0 でない画素」の印を cs_down で 1 段縮める (13 タップ: 2k + 1 + o + d, d = -2..2 を線形補間で読む)
std::vector<bool> down_mark(const std::vector<bool>& src, int o, int dst) {
    std::vector<bool> out(static_cast<std::size_t>(dst), false);
    const int n = static_cast<int>(src.size());
    for (int k = 0; k < dst; ++k) {
        for (int d = -2; d <= 2; ++d) {
            const double x = 2.0 * k + 1.0 + o + d - 0.5;  // 画素中心 = 番号 + 0.5
            const int t0 = static_cast<int>(std::floor(x));
            for (int t = t0; t <= t0 + 1; ++t)
                if (t >= 0 && t < n && src[static_cast<std::size_t>(t)]) out[static_cast<std::size_t>(k)] = true;
        }
    }
    return out;
}
bool inside(const std::vector<bool>& m, int a, int b) {
    for (int i = 0; i < static_cast<int>(m.size()); ++i)
        if (m[static_cast<std::size_t>(i)] && (i < a || i >= b)) return false;
    return true;
}
}  // namespace

TEST_CASE("level_rects: 縮めた段で 0 でない画素は必ず範囲の中") {
    unsigned seed = 12345;
    auto rnd = [&](int n) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 8) % static_cast<unsigned>(n));
    };
    for (int trial = 0; trial < 400; ++trial) {
        const Size work{1 + rnd(900), 1 + rnd(700)};
        const Pyramid p = make_pyramid(work, work.width * 0.5 + rnd(3) * 0.25, work.height * 0.5 + rnd(3) * 0.25, 1 + rnd(10));
        const int x0 = rnd(work.width), x1 = x0 + 1 + rnd(work.width - x0);
        const int y0 = rnd(work.height), y1 = y0 + 1 + rnd(work.height - y0);
        const auto rects = level_rects(p, {x0, y0, x1, y1});
        CHECK(rects.size() == p.size.size());
        std::vector<bool> mx(static_cast<std::size_t>(work.width)), my(static_cast<std::size_t>(work.height));
        for (int i = x0; i < x1; ++i) mx[static_cast<std::size_t>(i)] = true;
        for (int i = y0; i < y1; ++i) my[static_cast<std::size_t>(i)] = true;
        for (std::size_t l = 0; l < p.size.size(); ++l) {
            if (l > 0) {
                mx = down_mark(mx, p.ox[l], p.size[l].width);
                my = down_mark(my, p.oy[l], p.size[l].height);
            }
            CHECK(inside(mx, rects[l].x0, rects[l].x1));
            CHECK(inside(my, rects[l].y0, rects[l].y1));
            CHECK(rects[l].x1 <= p.size[l].width);
            CHECK(rects[l].y1 <= p.size[l].height);
        }
    }
}

TEST_CASE("expand_rect / down_rect: 空・端") {
    CHECK(expand_rect(PixelRect{}, 5, Size{10, 10}).empty());
    CHECK((expand_rect(PixelRect{2, 3, 4, 5}, 3, Size{6, 6}) == PixelRect{0, 0, 6, 6}));
    CHECK(down_rect(PixelRect{}, 0, 0, Size{10, 10}).empty());
    CHECK((full_rect(Size{7, 3}) == PixelRect{0, 0, 7, 3}));
}
