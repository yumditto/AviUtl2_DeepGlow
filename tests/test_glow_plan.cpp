#include <cmath>
#include <limits>
#include <utility>

#include "deepglow/glow_plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
GlowSettings gs(double radius, double falloff) {
    GlowSettings s;
    s.radius = radius;
    s.falloff = falloff;
    return s;
}
double sum(const std::vector<float>& w) {
    double s = 0.0;
    for (float v : w) s += v;
    return s;
}
}  // namespace

TEST_CASE("glow_plan: 半径 0 は光なし・余白なし") {
    const auto p = make_glow_plan(gs(0.0, 2.0), {300, 100}, true);
    CHECK(p.main.weights.empty());
    CHECK((p.margin == Margin{0, 0}));
    CHECK((p.canvas == Size{300, 100}));
}

TEST_CASE("glow_plan: 余白の基準は半径 × 2、フィルタオブジェクトは付けない") {
    const auto p = make_glow_plan(gs(100.0, 2.0), {300, 100}, true);
    CHECK(p.base_margin == 200);
    CHECK((p.base_canvas == Size{700, 500}));
    CHECK((p.canvas == expanded_size({300, 100}, p.margin)));
    const auto f = make_glow_plan(gs(100.0, 2.0), {1920, 1080}, false);
    CHECK((f.margin == Margin{0, 0}));
    CHECK((f.canvas == Size{1920, 1080}));
    CHECK((f.base_canvas == Size{1920, 1080}));
}

TEST_CASE("glow_plan: 段数は最後の段の σ が半径/2 に届く数") {
    // 半径 100 → σ 50。1.25 × 2^(L-1) = 50 → L-1 = log2(40) = 5.32 → 7 段、最後の段は 0.32
    const auto p = make_glow_plan(gs(100.0, 2.0), {300, 100}, true);
    CHECK(p.main.weights.size() == 7);
    CHECK(near(p.main.weights[6] / p.main.weights[0], std::log2(40.0) - 5.0, 1e-3));
}

TEST_CASE("glow_plan: 逆二乗 (p=2) は全段同じ重み") {
    const auto p = make_glow_plan(gs(160.0, 2.0), {1920, 1080}, false);  // σ 80 = 1.25 × 64 → ちょうど 7 段
    CHECK(p.main.weights.size() == 7);
    for (float w : p.main.weights) CHECK(near(w, kBaseGain));
}

TEST_CASE("glow_plan: 減衰を強くすると外側の段が軽くなる") {
    const auto p = make_glow_plan(gs(160.0, 3.0), {1920, 1080}, false);
    CHECK(near(p.main.weights[1] / p.main.weights[0], 0.5));
    const auto q = make_glow_plan(gs(160.0, 1.0), {1920, 1080}, false);
    CHECK(near(q.main.weights[1] / q.main.weights[0], 2.0));
}

TEST_CASE("glow_plan: 半径を少しずつ動かしても光の総量が飛ばない") {
    double prev = sum(make_glow_plan(gs(1.0, 2.0), {1920, 1080}, false).main.weights);
    for (double r = 1.05; r < 1500.0; r *= 1.05) {
        const double cur = sum(make_glow_plan(gs(r, 2.0), {1920, 1080}, false).main.weights);
        CHECK(cur >= prev - 1e-6);                  // 半径を大きくすると光は減らない
        CHECK(cur - prev < kBaseGain * 0.2);        // 段の切り替わりで急に増えない
        prev = cur;
    }
}

TEST_CASE("glow_plan: 小さい画像では段数が大きさで止まる") {
    const auto p = make_glow_plan(gs(5000.0, 2.0), {64, 16}, false);
    CHECK(p.main.weights.size() == 4);  // 短い辺 16 → 16,8,4,2
    CHECK(near(p.main.weights.back(), kBaseGain));
}

TEST_CASE("glow_plan: 不正な値でも落ちない") {
    CHECK(make_glow_plan(gs(NAN, 2.0), {100, 100}, true).main.weights.empty());
    CHECK(make_glow_plan(gs(-5.0, 2.0), {100, 100}, true).main.weights.empty());
    CHECK(!make_glow_plan(gs(50.0, NAN), {100, 100}, true).main.weights.empty());
    CHECK(make_glow_plan(gs(50.0, 2.0), {0, 0}, true).main.weights.empty());
}

// ---- S3 / S3.1 ----
namespace {
GlowSettings settings(double radius) {
    GlowSettings s;
    s.radius = radius;
    return s;
}
bool is_multiple(int v, int a) { return a > 0 && v % a == 0; }
}  // namespace

TEST_CASE("glow_plan: 縦横比 1 は写すだけ (変換なし)、作業空間 = キャンバスを偶数に揃えた大きさ (1.4.0 と同じ)") {
    auto s = settings(100.0);
    s.angle_deg = 37.0;  // 均等なら角度は関係ない
    const auto p = make_glow_plan(s, {701, 501}, false);
    CHECK(!p.main.warp.stretched);
    CHECK((p.main.warp.work == Size{702, 502}));
    CHECK(near(p.main.warp.origin[0], 350.5) && near(p.main.warp.origin[1], 250.5));
    CHECK(p.main.warp.taps == 1);
    CHECK(p.main.pyramid.size.size() == p.main.weights_rgb.size());
}

TEST_CASE("glow_plan: 段 0 を合成で作るのは 変換なし・開始段 0・4 段以上 (S14)") {
    auto s = settings(100.0);
    CHECK(make_glow_plan(s, {640, 360}, true).fuse_level0);
    s.aspect = 1.5;
    CHECK(!make_glow_plan(s, {640, 360}, true).fuse_level0);
    s.aspect = 1.0;
    s.downsample = 1;
    CHECK(!make_glow_plan(s, {640, 360}, true).fuse_level0);
    s.downsample = 0;
    s.radius = 3.0;  // 段が少ない
    CHECK(!make_glow_plan(s, {640, 360}, true).fuse_level0);
    // 1.4.0 と同じ: 筋・光条・「グローの入力」の表示があると段 0 を合成で作らない (丸いグローだけのときに限る)
    s.radius = 100.0;
    s.streak.enabled = true;
    auto p = make_glow_plan(s, {640, 360}, true);
    CHECK(!p.fuse_level0 && !p.main_only);
    s.streak.enabled = false;
    s.rays.enabled = true;
    p = make_glow_plan(s, {640, 360}, true);
    CHECK(!p.fuse_level0 && !p.main_only);
    s.rays.enabled = false;
    s.view_input = true;
    CHECK(!make_glow_plan(s, {640, 360}, true).fuse_level0);
    s.view_input = false;
    p = make_glow_plan(s, {640, 360}, true);
    CHECK(p.fuse_level0 && p.main_only);
}

TEST_CASE("glow_plan: 段数は偶数に揃える前の大きさで決める (1.4.0 と同じ)") {
    auto s = settings(3000.0);
    CHECK(make_glow_plan(s, {1000, 3}, false).main.levels() == 1);   // 3 → 1 段 (4 に揃えても段は増やさない)
    CHECK(make_glow_plan(s, {1000, 7}, false).main.levels() == 2);
    CHECK(make_glow_plan(s, {1000, 8}, false).main.levels() == 3);
    CHECK(make_glow_plan(s, {1000, 15}, false).main.levels() == 3);
    CHECK(make_glow_plan(s, {1000, 16}, false).main.levels() == 4);
}

TEST_CASE("glow_plan: 光条の太さ 0 / 0.5 / 1 で 1:32 / 1:16 / 1:8 (1.4.0 と同じ)") {
    auto s = settings(50.0);
    s.rays.enabled = true;
    s.rays.length = 4.0;
    s.rays.count = 4;
    for (auto [th, k] : {std::pair{0.0, 32.0}, std::pair{0.5, 16.0}, std::pair{1.0, 8.0}}) {
        s.rays.thickness = th;
        const auto p = make_glow_plan(s, {640, 360}, true);
        CHECK(!p.rays.empty());
        CHECK(near(p.rays[0].warp.b[0], k, 1e-3));  // 角度 0 の線: 作業空間の 1px = キャンバスの k px
    }
}

TEST_CASE("glow_plan: 広げる量で余白が減る (S8)") {
    auto s = settings(100.0);
    s.expand_amount = 0.5;
    CHECK(make_glow_plan(s, {300, 100}, true).base_margin == 100);
    s.expand_amount = 0.0;
    CHECK((make_glow_plan(s, {300, 100}, true).margin == Margin{0, 0}));
}

TEST_CASE("glow_plan: 光条は 本数/2 本の線、短い方 0 で 1 本おきを作らない (S10)") {
    auto s = settings(50.0);
    s.rays.enabled = true;
    s.rays.count = 8;
    auto p = make_glow_plan(s, {400, 300}, true);
    CHECK(p.rays.size() == 4);
    for (const auto& r : p.rays) CHECK(r.warp.stretched);
    s.rays.short_ratio = 0.0;
    p = make_glow_plan(s, {400, 300}, true);
    CHECK(p.rays.size() == 2);
    s.rays.count = 12;
    s.rays.short_ratio = 0.5;
    CHECK(make_glow_plan(s, {400, 300}, true).rays.size() == 6);
    // 余白は光条の長さに合わせて広がる
    s.rays.length = 4.0;
    CHECK(make_glow_plan(s, {400, 300}, true).base_margin == 400);
    s.rays.enabled = false;
    CHECK(make_glow_plan(s, {400, 300}, true).rays.empty());
}

TEST_CASE("glow_plan: 光芒の余白は 長さ / (1 - 長さ) × 中心から角までの距離 (S13)") {
    ShineSettings sh;
    sh.enabled = true;
    sh.length = 0.5;
    CHECK(shine_margin({300, 400}, sh) == 250);  // 角まで 250 → 250 × 0.5 / 0.5
    sh.cx = 150;
    CHECK(shine_margin({300, 400}, sh) == static_cast<int>(std::ceil(std::hypot(300.0, 200.0))));
    sh.enabled = false;
    CHECK(shine_margin({300, 400}, sh) == 0);
    // 広げる量は切り上げる前に掛ける (1.4.0 と同じ): 角まで 837.4 → × 3 = 2512.2 → × 0.81 = 2034.9 → 2035
    sh.enabled = true;
    sh.cx = 0;
    sh.length = 0.75;
    CHECK(shine_margin({1280, 1080}, sh, 0.81) == 2035);
}

TEST_CASE("blur_kernel: 重みの和は 1、組は線形補間の位置 (S11)") {
    for (int q = 0; q < 3; ++q) {
        const auto qp = quality_params(static_cast<Quality>(q));
        const auto k = blur_kernel(qp.blur_sigma, qp.taps);
        const double total = k.bk0[0] + 2.0 * (k.bk0[2] + k.bk1[0]);
        CHECK(near(total, 1.0, 1e-5));
        CHECK(k.bk1[1] >= 1.0f && k.bk1[1] <= 2.0f);
        CHECK(k.bk0[1] > 1.0f && k.bk0[1] < 2.0f);
    }
    const auto k = blur_kernel(1.0, 0);
    CHECK(near(k.bk0[0], 1.0) && k.bk1[1] == 0.0f);
}

TEST_CASE("blur_kernel: 品質ごとの重みが 1.4.0 と同じ (低 σ0.8・標準 σ1 は 5 タップ、高 σ1.5 は 9 タップ)") {
    auto k = blur_kernel(quality_params(Quality::Low).blur_sigma, quality_params(Quality::Low).taps);
    CHECK(near(k.bk0[0], 0.499116, 1e-5) && near(k.bk0[1], 1.08756, 1e-5) && near(k.bk0[2], 0.250442, 1e-5) && k.bk1[1] == 1.0f);
    k = blur_kernel(quality_params(Quality::Standard).blur_sigma, quality_params(Quality::Standard).taps);
    CHECK(near(k.bk0[0], 0.40262, 1e-5) && near(k.bk0[1], 1.18243, 1e-5) && near(k.bk0[2], 0.29869, 1e-5) && k.bk1[1] == 1.0f);
    k = blur_kernel(quality_params(Quality::High).blur_sigma, quality_params(Quality::High).taps);
    CHECK(near(k.bk0[0], 0.26656, 1e-5) && near(k.bk0[1], 1.33924, 1e-5) && near(k.bk0[2], 0.323031, 1e-5));
    CHECK(near(k.bk0[3], 3.17429, 1e-5) && near(k.bk1[0], 0.0436894, 1e-5) && k.bk1[1] == 2.0f);
}

TEST_CASE("glow_plan: 縦横比の効きは 0 / 2 で 1:8 まで") {
    double kx = 0, ky = 0;
    aspect_axes(1.0, kx, ky);
    CHECK(near(kx, 1.0) && near(ky, 1.0));
    aspect_axes(2.0, kx, ky);
    CHECK(near(kx, 1.0) && near(ky, 0.125));
    aspect_axes(0.0, kx, ky);
    CHECK(near(kx, 0.125) && near(ky, 1.0));
    aspect_axes(1.5, kx, ky);
    CHECK(near(ky, std::exp2(-1.5)));
}

TEST_CASE("glow_plan: 縦横比 2 は横を 1/8 に縮めた作業空間、光の幅は半径の 1/8 残る") {
    auto s = settings(100.0);
    s.aspect = 2.0;
    const auto p = make_glow_plan(s, {700, 500}, false);
    CHECK(p.main.warp.stretched);
    const int align = 1 << (static_cast<int>(p.main.weights.size()) - 1);
    CHECK(p.main.warp.work.width >= 88 && p.main.warp.work.width < 88 + std::max(align, 2));  // 700/8 = 87.5
    CHECK(p.main.warp.work.height >= 500);
    // 作業空間の半径 12.5 → σ 6.25 → 1.25 × 2^(L-1) = 6.25 → 3.32 段 → 4 段
    CHECK(p.main.weights.size() == 4);
    CHECK(p.main.warp.taps == 8);
    CHECK(near(static_cast<double>(p.main.warp.step[0]) * p.main.warp.taps, 8.0, 1e-4));
    CHECK(near(p.main.warp.origin[0], p.main.warp.work.width / 2));
}

TEST_CASE("glow_plan: 縦横比を少しずつ動かしても作業空間の格子がずれない (中心は画素の境目)") {
    auto s = settings(100.0);
    for (double a = 1.9; a <= 2.0; a += 0.002) {
        s.aspect = a;
        const auto p = make_glow_plan(s, {300, 100}, true);
        CHECK(near(p.main.warp.origin[0], std::round(p.main.warp.origin[0])));
        CHECK(near(p.main.warp.origin[1], std::round(p.main.warp.origin[1])));
        CHECK(is_multiple(p.main.warp.work.width, 2) && is_multiple(p.main.warp.work.height, 2));
    }
}

TEST_CASE("glow_plan: 角度 90 で縮める軸が縦になる") {
    auto s = settings(100.0);
    s.aspect = 2.0;
    s.angle_deg = 90.0;
    const auto p = make_glow_plan(s, {700, 500}, false);
    // 作業空間は回した向き: 作業空間の x = キャンバスの縦 (縮める)、y = キャンバスの横
    CHECK(p.main.warp.work.width >= 63 && p.main.warp.work.width <= 70);  // 500/8 = 62.5
    CHECK(p.main.warp.work.height >= 700);
    CHECK(near(p.main.warp.step[0], 0.0, 1e-4));  // 読む方向はキャンバスの縦
    CHECK(near(std::fabs(static_cast<double>(p.main.warp.step[1])) * p.main.warp.taps, 8.0, 1e-3));
}

TEST_CASE("glow_plan: A と B は逆行列") {
    auto s = settings(80.0);
    s.aspect = 1.6;
    s.angle_deg = 30.0;
    const auto p = make_glow_plan(s, {400, 300}, true);
    const float* a = p.main.warp.a;
    const float* b = p.main.warp.b;
    CHECK(near(a[0] * b[0] + a[1] * b[2], 1.0, 1e-5));
    CHECK(near(a[0] * b[1] + a[1] * b[3], 0.0, 1e-5));
    CHECK(near(a[2] * b[0] + a[3] * b[2], 0.0, 1e-5));
    CHECK(near(a[2] * b[1] + a[3] * b[3], 1.0, 1e-5));
}

TEST_CASE("glow_plan: ガウスは隣り合う 2 段で、光の総量は一定") {
    auto s = settings(160.0);  // σ 80 = 1.25 × 64 → 6 段目ちょうど
    s.mode = GlowMode::Gaussian;
    auto p = make_glow_plan(s, {1920, 1080}, false);
    CHECK(near(sum(p.main.weights), kGaussGain));
    CHECK(near(p.main.weights.back(), kGaussGain));
    s.radius = 226.0;  // 6.5 段目くらい
    p = make_glow_plan(s, {1920, 1080}, false);
    CHECK(p.main.weights.size() == 8);
    CHECK(near(sum(p.main.weights), kGaussGain));
    CHECK(p.main.weights[6] > 0.0f && p.main.weights[7] > 0.0f);
    CHECK(p.main.weights[5] == 0.0f);
}

TEST_CASE("glow_plan: ダウンサンプリングは下の段を飛ばし、光の総量は変えない") {
    auto s = settings(160.0);
    const auto a = make_glow_plan(s, {1920, 1080}, false);
    s.downsample = 2;
    const auto b = make_glow_plan(s, {1920, 1080}, false);
    CHECK(b.main.start_level == 2);
    CHECK(b.main.weights[0] == 0.0f && b.main.weights[1] == 0.0f);
    CHECK(near(sum(a.main.weights), sum(b.main.weights)));
    s.downsample = 3;
    s.radius = 2.0;  // 段が 1 つしかないときは飛ばせない
    CHECK(make_glow_plan(s, {1920, 1080}, false).main.start_level == 0);
}

TEST_CASE("glow_plan: 画像を広げない設定では余白 0") {
    auto s = settings(100.0);
    s.expand = false;
    const auto p = make_glow_plan(s, {300, 100}, true);
    CHECK((p.margin == Margin{0, 0}));
    CHECK((p.canvas == Size{300, 100}));
}

TEST_CASE("glow_plan: 品質で段 0 のぼけ幅が変わる") {
    CHECK(quality_params(Quality::Low).level_sigma0 < quality_params(Quality::Standard).level_sigma0);
    CHECK(quality_params(Quality::High).level_sigma0 > quality_params(Quality::Standard).level_sigma0);
    CHECK(quality_params(Quality::High).taps > quality_params(Quality::Standard).taps);
}

TEST_CASE("glow_plan: 筋は無効なら空、有効なら細長い作業空間") {
    auto s = settings(100.0);
    CHECK(make_glow_plan(s, {300, 100}, true).streak.empty());
    s.streak.enabled = true;
    s.streak.length = 3.0;
    s.streak.thickness = 0.0;  // 1:128
    const auto p = make_glow_plan(s, {300, 100}, true);
    CHECK(!p.streak.empty());
    CHECK(p.streak.warp.stretched);
    CHECK(p.streak.warp.taps == kMaxWarpTaps);
    CHECK(p.base_margin == 600);  // 長さ 300 × 2
    CHECK(p.streak.warp.work.width < p.canvas.width / 64);
    s.streak.thickness = 1.0;  // 1:2
    CHECK(make_glow_plan(s, {300, 100}, true).streak.warp.taps == 2);
}

TEST_CASE("blur_reach: blur_tex が読む画素の範囲を含む (S16)") {
    for (int taps = 0; taps <= 4; ++taps) {
        for (double sigma : {0.3, 0.8, 1.0, 1.7, 3.0}) {
            const BlurKernel k = blur_kernel(sigma, taps);
            const int r = blur_reach(k);
            const int pairs = static_cast<int>(k.bk1[1]);
            const float off[5] = {-k.bk0[3], -k.bk0[1], 0.0f, k.bk0[1], k.bk0[3]};
            for (int i = 0; i < 5; ++i) {
                if (std::abs(i - 2) > pairs) continue;
                // 書く画素 0 の中心 0.5 + off を線形補間で読む → 画素 floor(off) と floor(off) + 1
                const int t0 = static_cast<int>(std::floor(0.5 + off[i] - 0.5));
                CHECK(t0 >= -r);
                CHECK(t0 + 1 <= r);
            }
        }
    }
}

TEST_CASE("write_guard: 段 1 の縮小と段 0 のぼかし 2 回分を含む (S16)") {
    for (int taps = 0; taps <= 4; ++taps) {
        const BlurKernel k = blur_kernel(1.7, taps);
        CHECK(write_guard(k) >= 7);
        CHECK(write_guard(k) >= 2 * blur_reach(k));
    }
}

TEST_CASE("warp_rect: 読む線が光の元の範囲に触れる作業空間の画素は必ず範囲の中 (S16)") {
    unsigned seed = 777;
    auto rnd = [&]() {
        seed = seed * 1103515245u + 12345u;
        return static_cast<double>((seed >> 8) & 0xffff) / 65535.0;
    };
    for (int trial = 0; trial < 200; ++trial) {
        const Size canvas{40 + static_cast<int>(rnd() * 200), 30 + static_cast<int>(rnd() * 200)};
        const double th = rnd() * 6.283, sx = 0.05 + rnd() * 2.0, sy = 0.5 + rnd() * 2.0;
        Warp w;
        w.stretched = true;
        // A = 拡大 (sx, sy) × 回転 (-th)、B = A^-1
        const double c = std::cos(th), s = std::sin(th);
        const double a[4] = {sx * c, sx * s, -sy * s, sy * c};
        const double det = a[0] * a[3] - a[1] * a[2];
        for (int i = 0; i < 4; ++i) w.a[i] = static_cast<float>(a[i]);
        w.b[0] = static_cast<float>(a[3] / det);
        w.b[1] = static_cast<float>(-a[1] / det);
        w.b[2] = static_cast<float>(-a[2] / det);
        w.b[3] = static_cast<float>(a[0] / det);
        w.taps = 1 + static_cast<int>(rnd() * 16);
        w.smooth = trial % 2 ? 0.5f : 0.0f;  // なめらかな筋は 4 画素分読む (1.8.1)
        w.step[0] = static_cast<float>((rnd() - 0.5) * 3.0);
        w.step[1] = static_cast<float>((rnd() - 0.5) * 3.0);
        const Size work{20 + static_cast<int>(rnd() * 300), 20 + static_cast<int>(rnd() * 300)};
        w.work = work;
        w.origin[0] = static_cast<float>(work.width * 0.5);
        w.origin[1] = static_cast<float>(work.height * 0.5);
        const int x0 = static_cast<int>(rnd() * canvas.width), y0 = static_cast<int>(rnd() * canvas.height);
        const PixelRect r{x0, y0, x0 + 1 + static_cast<int>(rnd() * 20), y0 + 1 + static_cast<int>(rnd() * 20)};
        const PixelRect wr = warp_rect(r, w, canvas, work);
        for (int j = 0; j < work.height; ++j) {
            for (int i = 0; i < work.width; ++i) {
                // cs_warp と同じ: 作業空間の画素中心 → キャンバスの位置、線上を taps 回、線形補間で読む
                const double u0 = i + 0.5 - w.origin[0], u1 = j + 0.5 - w.origin[1];
                const double x = w.b[0] * u0 + w.b[1] * u1 + canvas.width * 0.5;
                const double y = w.b[2] * u0 + w.b[3] * u1 + canvas.height * 0.5;
                bool touch = false;
                for (int n = 0; n < warp_reads(w) && !touch; ++n) {
                    const double t = n - (warp_reads(w) - 1) * 0.5;
                    const double px = x + w.step[0] * t - 0.5, py = y + w.step[1] * t - 0.5;
                    const int tx = static_cast<int>(std::floor(px)), ty = static_cast<int>(std::floor(py));
                    touch = tx + 1 >= r.x0 && tx < r.x1 && ty + 1 >= r.y0 && ty < r.y1;
                }
                if (touch) {
                    CHECK(i >= wr.x0);
                    CHECK(i < wr.x1);
                    CHECK(j >= wr.y0);
                    CHECK(j < wr.y1);
                }
            }
        }
    }
}

namespace {
// ぼかしの重み (組を 1 画素ずつに戻したもの) の和と分散
void kernel_stats(const BlurKernel& k, double& sum, double& var) {
    sum = k.bk0[0];
    var = 0.0;
    const double wp[2] = {k.bk0[2], k.bk1[0]}, pos[2] = {k.bk0[1], k.bk0[3]};
    for (int pr = 0; pr < static_cast<int>(k.bk1[1]); ++pr) {
        const double a = 1 + 2 * pr, wb = wp[pr] * (pos[pr] - a), wa = wp[pr] - wb;
        sum += 2.0 * wp[pr];
        var += 2.0 * (wa * a * a + wb * (a + 1) * (a + 1));
    }
}
}  // namespace

TEST_CASE("なめらかな筋のぼかし: 広がりの合計は今までと同じ (1.8.1)") {
    for (const Quality q : {Quality::Low, Quality::Standard, Quality::High}) {
        const auto qp = quality_params(q);
        double s0, v0;
        kernel_stats(blur_kernel(qp.blur_sigma, qp.taps), s0, v0);
        for (const double k : {0.0, 0.25, 0.5, 1.0}) {
            const BlurKernel b = smooth_blur_kernel(qp.blur_sigma, qp.taps, k);
            double s, v;
            kernel_stats(b, s, v);
            CHECK(near(s, 1.0, 1e-5));
            // 箱 1/12 + 線形補間 1/6 と、B スプライン 1/3 を 2 回の間を k で混ぜた分散
            CHECK(near(v + (1.0 - k) * (1.0 / 12.0 + 1.0 / 6.0) + k * 2.0 / 3.0, v0 + 0.25, 1e-4));
            CHECK(b.bk1[1] == blur_kernel(qp.blur_sigma, qp.taps).bk1[1]);  // 組の数 (cs_upcombine の読む数) は同じ
            CHECK(blur_reach(b) <= blur_reach(blur_kernel(qp.blur_sigma, qp.taps)));  // 0 の範囲の計算はそのまま使える
            CHECK(b.bk0[2] >= 0.0f);
        }
    }
}

TEST_CASE("筋をなめらかに作るのは段が少ないときだけ (1.8.1)") {
    GlowSettings s;
    s.streak.enabled = true;
    const Size src{1920, 1080};
    // 初期値の半径 100 と、プリセットの「アナモルフィック」(半径 80・長さ 6・太さ 0.15) は今までと同じ
    CHECK(make_glow_plan(s, src, false).streak.warp.smooth == 0.0f);
    s.radius = 80.0;
    s.streak.length = 6.0;
    s.streak.thickness = 0.15;
    CHECK(make_glow_plan(s, src, false).streak.warp.smooth == 0.0f);
    s.streak = StreakSettings{};
    s.streak.enabled = true;
    double prev = 1.0;
    for (double r = 1.0; r <= 120.0; r += 0.5) {
        s.radius = r;
        const GlowPlan p = make_glow_plan(s, src, false);
        const double k = p.streak.warp.smooth;
        if (r <= 40.0) CHECK(k == 1.0);  // 階段が見えていた範囲
        CHECK(k <= prev);
        CHECK(prev - k < 0.1);  // 半径を動かしても飛ばない
        CHECK(warp_reads(p.streak.warp) == p.streak.warp.taps * (k > 0.0 ? 4 : 1));
        prev = k;
        CHECK(p.main.warp.smooth == 0.0f);
    }
    CHECK(prev == 0.0);
    // 筋以外 (縦横比・光条) は変えない
    s.radius = 8.0;
    s.aspect = 2.0;
    s.rays.enabled = true;
    const GlowPlan p = make_glow_plan(s, src, false);
    CHECK(p.main.warp.smooth == 0.0f);
    for (const auto& r : p.rays) CHECK(r.warp.smooth == 0.0f);
}

TEST_CASE("なめらかに作る筋の余白の基準: 光が切れないだけ広げる。それ以外は今までと同じ (1.8.1)") {
    GlowSettings s;
    s.streak.enabled = true;
    const Size src{300, 300};
    const auto margin = [&](double r, double strength) {
        s.radius = r;
        s.streak.gain = std::exp2(strength);
        return make_glow_plan(s, src, true).base_margin;
    };
    // 半径 100 (初期値) では強さによらず今までと同じ (半径 × 長さ 3 × 2)
    for (const double st : {-10.0, 0.0, 3.0, 10.0}) CHECK(margin(100.0, st) == 600);
    // 小さい半径: 強いほど広く、今までより狭くはならない。読む範囲 (6 画素 × 約 30px) より広くもしない
    for (const double r : {1.0, 8.0, 15.0, 25.0}) {
        int prev = 0;
        for (double st = -10.0; st <= 10.0; st += 0.5) {
            const int m = margin(r, st);
            CHECK(m >= static_cast<int>(std::ceil(r * 6.0)));
            CHECK(m >= prev);
            CHECK(m <= std::max(static_cast<int>(std::ceil(r * 6.0)), r < 25.0 ? 192 : 384));
            prev = m;
        }
    }
    CHECK(margin(15.0, 10.0) >= 150);  // 強さ 10 で縦に切れていた (今までは 90)
    CHECK(margin(8.0, -10.0) == 48);
    // 半径を動かしても余白が大きく飛ばない
    int prev = margin(1.0, 3.0);
    for (double r = 1.5; r <= 120.0; r += 0.5) {
        const int m = margin(r, 3.0);
        CHECK(std::abs(m - prev) <= 64);  // 次の段が入るところ (半径 25・50) で少し大きく変わる
        prev = m;
    }
    // 広げる量・広げない設定・筋なしには従う
    s.radius = 8.0;
    s.streak.gain = 1024.0;
    s.expand_amount = 0.5;
    CHECK(make_glow_plan(s, src, true).base_margin <= 96);
    s.expand_amount = 1.0;
    CHECK((make_glow_plan(s, src, false).margin == Margin{0, 0}));
    s.streak.enabled = false;
    CHECK(make_glow_plan(s, src, true).base_margin == 16);
    s.streak.enabled = true;
    s.streak.gain = std::numeric_limits<double>::quiet_NaN();
    CHECK(make_glow_plan(s, src, true).base_margin >= 48);
}
