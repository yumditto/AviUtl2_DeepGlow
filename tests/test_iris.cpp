// 絞り (アイリス。1.5.0) の計画のテスト
#include <cmath>
#include <numbers>

#include "deepglow/glow_plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

GlowSettings iris_settings(double radius, int blades = 6, double round = 0.0, double rot = 0.0) {
    GlowSettings s;
    s.radius = radius;
    s.mode = GlowMode::Iris;
    s.iris.blades = blades;
    s.iris.roundness = round;
    s.iris.rotation_deg = rot;
    return s;
}

bool is_pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

// 核の画素を全部足す (FFT の大きさの範囲。核の届く範囲の外は 0 のはず)
std::array<double, 3> kernel_sum(const IrisPlan& p, int reach) {
    std::array<double, 3> s{};
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x) {
            const auto k = iris_kernel_pixel(p, x, y);
            for (std::size_t c = 0; c < 3; ++c) s[c] += k[c];
        }
    return s;
}
}  // namespace

TEST_CASE("iris: 段・重み・段の位置は指数と同じ (絞りは外側の段の形だけを変える)") {
    for (double r : {5.0, 40.0, 100.0, 333.3, 900.0}) {
        GlowSettings e;
        e.radius = r;
        e.rgb_radius = {1.3, 1.0, 0.7};
        e.tint.mode = TintMode::Multicolor;
        e.tint.gradient = {{0.0, {1.0, 0.5, 0.2}}, {1.0, {0.2, 0.4, 1.0}}};
        GlowSettings i = e;
        i.mode = GlowMode::Iris;
        const auto pe = make_glow_plan(e, {800, 450}, false);
        const auto pi = make_glow_plan(i, {800, 450}, false);
        CHECK(pe.main.weights_rgb == pi.main.weights_rgb);
        CHECK(pe.main.level_pos == pi.main.level_pos);
        CHECK(pe.main.pyramid.size == pi.main.pyramid.size);
        CHECK(pe.margin == pi.margin);
        CHECK(!pe.iris.enabled);
    }
}

TEST_CASE("iris: exp_levels は level_weights (指数) と同じ段数") {
    // 指数の段数 = weights の数 (縮めない・半径倍率 1)
    for (double r = 0.5; r < 5000.0; r *= 1.37) {
        GlowSettings s;
        s.radius = r;
        const auto p = make_glow_plan(s, {1920, 1080}, false);
        const auto e = exp_levels(p.main.target, p.quality.level_sigma0, p.main.by_size);
        CHECK(e.levels == static_cast<int>(p.main.weights.size()));
    }
}

TEST_CASE("iris: 形の物差しは面積 π (羽根の数・丸みによらず光の広がりがそろう)") {
    for (int n : {3, 5, 6, 8, 16})
        for (double t : {0.0, 0.3, 1.0}) {
            IrisPlan p;
            p.blades = n;
            p.roundness = static_cast<float>(t);
            p.sector = static_cast<float>(2.0 * std::numbers::pi / n);
            p.apothem = static_cast<float>(std::cos(std::numbers::pi / n));
            p.phase = 0.3f;
            p.shape_scale = static_cast<float>(1.0 / iris_circumradius(n, t));
            // 物差し ≤ 1 の面積を数える
            const int g = 600;
            const double R = 2.0, h = 2.0 * R / g;
            int inside = 0;
            for (int y = 0; y < g; ++y)
                for (int x = 0; x < g; ++x)
                    if (iris_norm(p, -R + (x + 0.5) * h, -R + (y + 0.5) * h) <= 1.0) ++inside;
            CHECK(near(inside * h * h, std::numbers::pi, 0.02));
        }
    CHECK(near(iris_circumradius(6, 0.0), 1.0996, 1e-3));
    CHECK(near(iris_circumradius(4, 1.0), 1.0, 1e-9));
}

TEST_CASE("iris: 1 つ目の角は真上、回転は時計回り (y は下向き)") {
    const auto p = make_glow_plan(iris_settings(200.0, 6), {800, 450}, false).iris;
    CHECK(p.enabled);
    const double rc = iris_circumradius(6, 0.0);
    // 真上 (0, -1) は角 → 外接円の上: 物差し = 距離 / 外接円の半径
    CHECK(near(iris_norm(p, 0.0, -rc), 1.0, 1e-5));
    // 真横 (1, 0) は辺の上 (六角形で角は上下)。辺までの距離 = cos(30°) × 外接円の半径
    CHECK(near(iris_norm(p, rc * std::cos(std::numbers::pi / 6.0), 0.0), 1.0, 1e-5));
    const auto q = make_glow_plan(iris_settings(200.0, 6, 0.0, 30.0), {800, 450}, false).iris;
    // 30° 回すと、角は真上から時計回りに 30° (画面の右上) の向き
    const double a = -std::numbers::pi / 2.0 + std::numbers::pi / 6.0;
    CHECK(near(iris_norm(q, rc * std::cos(a), rc * std::sin(a)), 1.0, 1e-5));
}

TEST_CASE("iris: 核の合計 = 段 j 以上の重みの和 (帯の光の量)") {
    for (int blades : {3, 6, 9})
        for (double r : {30.0, 120.0}) {
            GlowSettings s = iris_settings(r, blades, 0.2);
            s.rgb_radius = {1.4, 1.0, 0.8};
            const auto plan = make_glow_plan(s, {320, 180}, false);
            const auto& p = plan.iris;
            CHECK(p.enabled);
            std::array<double, 3> w{};
            for (int i = p.level; i < plan.main.levels(); ++i)
                for (std::size_t c = 0; c < 3; ++c) w[c] += plan.main.weights_rgb[static_cast<std::size_t>(i)][c];
            const auto k = kernel_sum(p, p.extent + 2);
            for (std::size_t c = 0; c < 3; ++c) {
                CHECK(near(p.energy[c], w[c], 1e-6 * (1.0 + w[c])));
                CHECK(near(k[c], w[c], 0.01 * w[c] + 1e-9));  // 画素に並べた誤差 1% 以内 (シェーダは合計で割り直す)
            }
        }
}

TEST_CASE("iris: 核は届く範囲の外で 0、FFT の大きさは 2 の累乗で折り返しが重ならない") {
    for (double r : {10.0, 60.0, 250.0, 1200.0, 3000.0})
        for (Quality q : {Quality::Low, Quality::Standard, Quality::High}) {
            GlowSettings s = iris_settings(r, 3);
            s.quality = q;
            const auto plan = make_glow_plan(s, {1920, 1080}, false);
            const auto& p = plan.iris;
            if (!p.enabled) continue;
            const int cap = iris_fft_cap(q);
            CHECK(is_pow2(p.nx) && is_pow2(p.ny));
            CHECK(p.nx <= cap && p.ny <= cap);
            CHECK(p.nx >= p.size.width + p.extent && p.ny >= p.size.height + p.extent);
            CHECK(p.nx >= 2 * p.extent + 1 && p.ny >= 2 * p.extent + 1);
            CHECK((1 << p.log2x) == p.nx && (1 << p.log2y) == p.ny);
            CHECK((p.size == plan.main.pyramid.size[static_cast<std::size_t>(p.level)]));
            // 届く範囲のすぐ外 (どの向きでも) は 0
            for (int k = 0; k < 64; ++k) {
                const double a = k * std::numbers::pi / 32.0;
                const auto v = iris_kernel_at(p, (p.extent - 1.0) * std::cos(a), (p.extent - 1.0) * std::sin(a));
                CHECK(v[0] == 0.0 && v[1] == 0.0 && v[2] == 0.0);
            }
            CHECK(static_cast<int>(p.bands.size()) <= kIrisMaxBands);
        }
}

TEST_CASE("iris: 半径を少しずつ動かしても核が飛ばない (段数が変わる所も)") {
    // 段数が変わる半径 (σ0 = 1.25 で target = r/2 → r = 2.5 × 2^k) をまたいで、同じ段 j の核を比べる
    for (double edge : {40.0, 80.0, 160.0}) {
        const auto a = make_glow_plan(iris_settings(edge * 0.999), {1000, 700}, false);
        const auto b = make_glow_plan(iris_settings(edge * 1.001), {1000, 700}, false);
        CHECK(a.iris.enabled && b.iris.enabled);
        if (a.iris.level != b.iris.level) continue;
        CHECK(a.main.levels() + 1 == b.main.levels());
        double diff = 0.0, peak = 0.0;
        for (int x = 0; x < 200; ++x) {
            const auto ka = iris_kernel_pixel(a.iris, x, 0);
            const auto kb = iris_kernel_pixel(b.iris, x, 0);
            diff = std::max(diff, std::fabs(ka[1] - kb[1]));
            peak = std::max(peak, ka[1]);
        }
        CHECK(diff <= 0.01 * peak);
    }
}

TEST_CASE("iris: 段 j は FFT に入るいちばん細かい段。外に光が無いとき・入らないときは使わない") {
    // 小さい画像は段 0 から
    const auto small = make_glow_plan(iris_settings(20.0), {200, 100}, false);
    CHECK(small.iris.enabled && small.iris.level == 0);
    CHECK(!small.fuse_level0);
    // 1920x1080 の画面全体: 段 0 は 1024 に入らない
    const auto full = make_glow_plan(iris_settings(300.0), {1920, 1080}, false);
    CHECK(full.iris.enabled && full.iris.level >= 1);
    const auto& sz = full.main.pyramid.size[static_cast<std::size_t>(full.iris.level - 1)];
    // 1 つ細かい段では、核の届く範囲が 2 倍になって入らない
    const int ext_finer = 2 * (full.iris.extent - 3) + 2;
    CHECK(sz.width + ext_finer > 1024 || sz.height + ext_finer > 1024);
    // とても小さい半径で大きい画像: 光のある段が FFT に入らない → 指数と同じ
    const auto tiny = make_glow_plan(iris_settings(2.0), {3840, 2160}, false);
    CHECK(!tiny.iris.enabled);
    // ダウンサンプリング: 段 j は縮めた段より下にならない
    GlowSettings d = iris_settings(200.0);
    d.downsample = 2;
    const auto ds = make_glow_plan(d, {400, 300}, false);
    CHECK(ds.iris.enabled && ds.iris.level >= 2);
    // 種類が絞りでなければ計画しない
    GlowSettings e = iris_settings(200.0);
    e.mode = GlowMode::Exponential;
    CHECK(!make_glow_plan(e, {400, 300}, false).iris.enabled);
}

TEST_CASE("iris: 余白は三角形のように角が遠い形だけ広げる") {
    const auto hex = make_glow_plan(iris_settings(100.0, 6), {300, 100}, true);
    CHECK(hex.base_margin == 200);  // 指数と同じ (√2 × 1.10 < 2)
    const auto tri = make_glow_plan(iris_settings(100.0, 3), {300, 100}, true);
    CHECK(tri.base_margin == static_cast<int>(std::ceil(100.0 * iris_reach({3, 0.0, 0.0}))));
    CHECK(tri.base_margin > 200);
}

TEST_CASE("iris: 広い光 (レンズダート) の割合") {
    const auto plan = make_glow_plan(iris_settings(400.0), {640, 360}, false);
    const auto& p = plan.iris;
    CHECK(p.enabled);
    const auto all = iris_wide_scale(p, p.level);
    for (float v : all) CHECK(near(v, 1.0, 1e-6));
    const int n = plan.main.levels();
    const auto outer = iris_wide_scale(p, n - 3);
    double e3 = 0.0, ej = 0.0;
    for (int i = p.level; i < n; ++i) {
        ej += plan.main.weights_rgb[static_cast<std::size_t>(i)][1];
        if (i >= n - 3) e3 += plan.main.weights_rgb[static_cast<std::size_t>(i)][1];
    }
    CHECK(near(outer[1], e3 / ej, 1e-5));
}

TEST_CASE("iris: 輪郭のくっきり 0 は今までと同じ、上げると帯ごとの光の量はそのままで縁のくっきりした形が重なる") {
    GlowSettings s = iris_settings(150.0, 6, 0.0, 10.0);
    s.rgb_radius = {1.3, 1.0, 0.8};
    const auto p0 = make_glow_plan(s, {320, 180}, false);
    CHECK(p0.iris.edge == 0.0f);
    for (const auto& b : p0.iris.bands)
        for (std::size_t c = 0; c < 3; ++c) CHECK(b.flat[c] == 0.0f);
    const double rc = iris_circumradius(6, 0.0);
    const double a = -std::numbers::pi / 2.0 + 10.0 * std::numbers::pi / 180.0;  // 角の向き (真上 + 回転)
    for (double k : {0.3, 1.0}) {
        GlowSettings e = s;
        e.iris.edge = k;
        const auto pk = make_glow_plan(e, {320, 180}, false);
        const auto& p = pk.iris;
        CHECK(p.enabled && p.level == p0.iris.level && p.nx == p0.iris.nx && p.extent == p0.iris.extent);
        CHECK(p.bands.size() == p0.iris.bands.size());
        if (p.bands.size() != p0.iris.bands.size()) continue;
        for (std::size_t c = 0; c < 3; ++c) CHECK(p.mean_pos[c] == p0.iris.mean_pos[c]);
        for (std::size_t b = 0; b < p.bands.size(); ++b) {
            const auto& bk = p.bands[b];
            for (std::size_t c = 0; c < 3; ++c) {
                CHECK(near(bk.density[c], (1.0 - k) * p0.iris.bands[b].density[c], 1e-6 * p0.iris.bands[b].density[c] + 1e-12));
                if (bk.energy[c] <= 0.0f) continue;
                // 平らな形の光の量 = k × 帯の光の量 (面積 π ρ1²)
                const double rho1 = 1.0 / std::sqrt(static_cast<double>(bk.inv_rho1_sq[c]));
                CHECK(near(bk.flat[c] * std::numbers::pi * rho1 * rho1, k * bk.energy[c], 1e-5 * bk.energy[c]));
                // 帯の縁 (角の向き) のすぐ内と外で、その帯の平らな形の値だけ飛ぶ
                const double d = rho1 * rc;
                const auto in = iris_kernel_at(p, (d - 0.01) * std::cos(a), (d - 0.01) * std::sin(a));
                const auto out = iris_kernel_at(p, (d + 0.01) * std::cos(a), (d + 0.01) * std::sin(a));
                double jump = 0.0;  // 同じ大きさの縁を持つ帯 (色ごとに外側が違うと重ならない) の分
                for (const auto& o : p.bands)
                    if (o.energy[c] > 0.0f && std::fabs(1.0 / std::sqrt(static_cast<double>(o.inv_rho1_sq[c])) - rho1) < 1e-6) jump += o.flat[c];
                CHECK(near(in[c] - out[c], jump, 0.02 * jump + 1e-6 * in[c]));
            }
        }
        // 合計 (光の量) は変わらない
        const auto sum = kernel_sum(p, p.extent + 2);
        for (std::size_t c = 0; c < 3; ++c) CHECK(near(sum[c], p.energy[c], 0.02 * p.energy[c]));
        // 広い光の割合は変わらない (帯ごとの光の量が同じ)
        const int n = pk.main.levels();
        const auto w0 = iris_wide_scale(p0.iris, n - 3), wk = iris_wide_scale(p, n - 3);
        for (std::size_t c = 0; c < 3; ++c) CHECK(wk[c] == w0[c]);
    }
}

TEST_CASE("iris: 形だけの計画 (表示「絞りの形」。1.9.0) は、光の計画と同じ形になる") {
    for (double reach : {0.0, 1.3}) {
        IrisSettings s;
        s.blades = 5;
        s.roundness = 0.3;
        s.rotation_deg = 40.0;
        s.image_reach = reach;
        GlowSettings g;
        g.radius = 80.0;
        g.mode = GlowMode::Iris;
        g.iris = s;
        const IrisPlan a = iris_form(s), b = make_glow_plan(g, {640, 360}, false).iris;
        CHECK(!a.enabled && a.bands.empty() && b.enabled);
        CHECK(a.image == b.image && a.phase == b.phase && a.sector == b.sector && a.apothem == b.apothem);
        CHECK(a.shape_scale == b.shape_scale && a.roundness == b.roundness);
    }
}

TEST_CASE("iris: 表示「絞りの形」の大きさは、形のいちばん遠い所が短い辺の 45%") {
    // 形の半径 (シェーダの物差し): 中心からの距離 r × shape_scale / (その向きの輪郭) が iris_view_radius に届く所が縁
    IrisSettings s;
    s.blades = 6;
    const IrisPlan hex = iris_form(s);
    CHECK(near(iris_view_radius(hex, {640, 360}) / hex.shape_scale, 0.45 * 360, 1e-6));  // 6 角形の角 (輪郭 1.0)
    CHECK(near(iris_view_radius(hex, {200, 900}) / hex.shape_scale, 0.45 * 200, 1e-6));
    s.image_reach = 1.6;  // 画像の形: いちばん遠い所が、同じ面積の円の半径の 1.6 倍
    const IrisPlan image = iris_form(s);
    CHECK(near(iris_view_radius(image, {640, 360}) * 1.6, 0.45 * 360, 1e-4));
    CHECK(iris_view_radius(hex, {1, 1}) >= 0.5 && iris_view_radius(image, {0, 0}) >= 0.5);  // 0 で割らない
}
