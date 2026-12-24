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

// ---- 重なりの数と間隔 (1.10.0) ----
namespace {
GlowSettings counted_settings(double radius, int count, double spacing, double edge) {
    GlowSettings s = iris_settings(radius);
    s.iris.count = count;
    s.iris.spacing = spacing;
    s.iris.edge = edge;
    return s;
}

// 段 j より内側の重みと、FFT で作る光の量の合計
std::array<double, 3> all_light(const IrisPlan& p) {
    std::array<double, 3> t{p.energy[0], p.energy[1], p.energy[2]};
    for (const auto& w : p.inner)
        for (std::size_t c = 0; c < 3; ++c) t[c] += w[c];
    return t;
}
}  // namespace

TEST_CASE("iris: 重なりの大きさの並び: 0 は等間隔、1 は等しい比、最後はいつもいちばん外側") {
    for (int n : {1, 2, 5, 15, 32})
        for (double end : {0.5, 2.0, 5.3}) {
            const auto even = iris_sizes(end, 0.5, n, 0.0), wide = iris_sizes(end, 0.5, n, 1.0), mid = iris_sizes(end, 0.5, n, 0.5);
            CHECK(static_cast<int>(even.size()) == n && static_cast<int>(wide.size()) == n);
            CHECK(near(even.back(), end, 1e-12) && near(wide.back(), end, 1e-12) && near(mid.back(), end, 1e-12));
            for (int k = 0; k < n; ++k) {
                const auto u = static_cast<std::size_t>(k);
                CHECK(near(std::exp2(even[u] - end), (k + 1.0) / n, 1e-9));
                if (n > 1) CHECK(near(wide[u], std::min(0.5, end - 1.0) + k * (end - std::min(0.5, end - 1.0)) / (n - 1), 1e-9));
                CHECK(mid[u] >= std::min(even[u], wide[u]) - 1e-9 && mid[u] <= std::max(even[u], wide[u]) + 1e-9);
                if (k > 0) CHECK(even[u] > even[u - 1] && wide[u] > wide[u - 1] && mid[u] > mid[u - 1]);
            }
        }
    CHECK(iris_sizes(3.0, 0.5, 999, 0.5).size() == static_cast<std::size_t>(kIrisMaxSteps));
    CHECK(iris_sizes(3.0, 0.5, -4, std::nan("")).size() == 1);
}

TEST_CASE("iris: 重なりの数 0 は今までと同じ。間隔は数を決めたときだけ効く") {
    GlowSettings a = iris_settings(150.0), b = a;
    a.iris.edge = b.iris.edge = 0.6;
    b.iris.spacing = 0.1;
    const auto pa = make_glow_plan(a, {640, 360}, true), pb = make_glow_plan(b, {640, 360}, true);
    CHECK(pa.iris.enabled && pa.iris.steps.empty() && pa.iris.inner.empty() && pb.iris.steps.empty());
    CHECK(pa.margin == pb.margin && pa.iris.bands.size() == pb.iris.bands.size());
    for (std::size_t i = 0; i < pa.iris.bands.size(); ++i)
        for (std::size_t c = 0; c < 3; ++c) CHECK(pa.iris.bands[i].flat[c] == pb.iris.bands[i].flat[c] && pa.iris.bands[i].flat[c] > 0.0f);
}

TEST_CASE("iris: 重なりの数・間隔・輪郭のくっきりを変えても、光の量は変わらない") {
    for (double radius : {4.0, 30.0, 140.0, 600.0})
        for (int n : {1, 3, 7, 32})
            for (double sp : {0.0, 0.5, 1.0})
                for (double edge : {0.0, 0.4, 1.0})
                    for (double falloff : {1.0, 2.0, 3.5})
                        for (int down : {0, 2}) {
                            GlowSettings s = counted_settings(radius, n, sp, edge);
                            s.falloff = falloff;
                            s.downsample = down;
                            s.rgb_radius = {1.5, 1.0, 0.6};
                            const auto plan = make_glow_plan(s, {900, 500}, false);
                            GlowSettings auto_s = s;
                            auto_s.iris.count = 0;
                            const auto base = make_glow_plan(auto_s, {900, 500}, false);
                            CHECK(plan.iris.enabled == base.iris.enabled);
                            if (!plan.iris.enabled) continue;
                            // FFT の大きさ・段・届く範囲は同じ (重さが変わらない)
                            CHECK(plan.iris.level == base.iris.level && plan.iris.nx == base.iris.nx && plan.iris.extent == base.iris.extent);
                            CHECK(static_cast<int>(plan.iris.inner.size()) == plan.iris.level);
                            const auto got = all_light(plan.iris);
                            std::array<double, 3> want{};
                            for (const auto& w : base.main.weights_rgb)
                                for (std::size_t c = 0; c < 3; ++c) want[c] += w[c];
                            for (std::size_t c = 0; c < 3; ++c) CHECK(near(got[c], want[c], 1e-5 * want[c]));
                            for (const auto& w : plan.iris.inner)
                                for (float v : w) CHECK(v >= 0.0f && std::isfinite(v));
                            for (const auto& st : plan.iris.steps)
                                for (std::size_t c = 0; c < 3; ++c) CHECK(std::isfinite(st.value[c]) && std::isfinite(st.inv_rho_sq[c]) && st.value[c] >= 0.0f);
                            CHECK(plan.iris.steps.size() <= static_cast<std::size_t>(n) && (edge > 0.0 || plan.iris.steps.empty()));
                        }
}

TEST_CASE("iris: 数を決めた形の縁は、並びの大きさの所にある。核の合計は光の量") {
    GlowSettings s = counted_settings(120.0, 5, 0.0, 0.8);
    s.iris.blades = 4;
    const auto plan = make_glow_plan(s, {500, 400}, false);
    const auto& p = plan.iris;
    CHECK(p.enabled && p.steps.size() == 5);
    const double r = std::sqrt(2.0) * 120.0 / std::ldexp(1.0, p.level), rc = iris_circumradius(4, 0.0);
    for (std::size_t k = 0; k < p.steps.size(); ++k) {
        const double rho = 1.0 / std::sqrt(static_cast<double>(p.steps[k].inv_rho_sq[1]));
        CHECK(near(rho, r * static_cast<double>(k + 1) / 5.0, 1e-3 * r));
        const auto in = iris_kernel_at(p, 0.0, -(rho * rc - 0.01)), out = iris_kernel_at(p, 0.0, -(rho * rc + 0.01));
        CHECK(in[1] - out[1] > 0.9 * p.steps[k].value[1]);
        CHECK(near(p.steps[k].value[1] * std::numbers::pi * rho * rho, p.steps[k].energy[1], 1e-5 * p.steps[k].energy[1]));
        CHECK(near(p.steps[k].energy[1], p.steps[0].energy[1], 1e-5));  // 減衰 2 なら、どの形も光の量は同じ
    }
    const auto sum = kernel_sum(p, p.extent + 2);
    CHECK(near(sum[1], p.energy[1], 0.02 * p.energy[1]));
    CHECK(p.mean_pos[1] > 0.0f && p.mean_pos[1] < 1.0f);
    // 減衰を下げると外側の形ほど光が多い
    s.falloff = 1.0;
    const auto low = make_glow_plan(s, {500, 400}, false).iris;
    CHECK(low.steps.back().energy[1] > 3.0f * low.steps.front().energy[1]);
}

TEST_CASE("iris: 半径・間隔を少しずつ動かしても、数を決めた光が飛ばない") {
    const auto profile = [](const GlowSettings& s) {
        // 段 j の核と、内側の段のガウスを足した、中心から右への明るさ (キャンバスの px)
        const auto plan = make_glow_plan(s, {1500, 900}, false);
        const auto& p = plan.iris;
        std::vector<double> v;
        const double k = std::ldexp(1.0, p.level);
        constexpr int kFine = 10;  // 3px ごとに平均する (縁が動いただけで差が大きく出ないように)
        for (int bin = 0; bin < 140; ++bin) {
            double mean = 0.0;
            for (int f = 0; f < kFine; ++f) {
                const double x = 2.0 + 3.0 * (bin + (f + 0.5) / kFine);
                double sum = iris_kernel_at(p, x / k, 0.0)[1] / (k * k);
                for (std::size_t i = 0; i < p.inner.size(); ++i) {
                    const double sg = plan.quality.level_sigma0 * std::ldexp(1.0, static_cast<int>(i));
                    sum += p.inner[i][1] * std::exp(-0.5 * x * x / (sg * sg)) / (2.0 * std::numbers::pi * sg * sg);
                }
                mean += sum * x * x / kFine;  // どの距離でも同じくらいの大きさにそろえる
            }
            v.push_back(mean);
        }
        return v;
    };
    const auto gap = [&](const GlowSettings& a, const GlowSettings& b) {
        const auto x = profile(a), y = profile(b);
        double d = 0.0, m = 0.0;
        for (std::size_t i = 0; i < x.size(); ++i) {
            d += std::fabs(x[i] - y[i]);
            m += std::fabs(x[i]);
        }
        return d / m;
    };
    double worst = 0.0;
    for (double sp : {0.0, 0.5, 1.0})
        for (double r = 20.0; r < 250.0; r *= 1.07) {
            const auto a = counted_settings(r, 7, sp, 0.7), b = counted_settings(r * 1.0005, 7, sp, 0.7);
            const auto pa = make_glow_plan(a, {1500, 900}, false), pb = make_glow_plan(b, {1500, 900}, false);
            if (pa.iris.level != pb.iris.level) continue;
            worst = std::max(worst, gap(a, b));
        }
    CHECK(worst < 0.01);
    for (double t = 0.0; t < 1.0; t += 0.06) worst = std::max(worst, gap(counted_settings(100.0, 9, t, 0.7), counted_settings(100.0, 9, t + 0.0005, 0.7)));
    CHECK(worst < 0.01);
}

TEST_CASE("iris: 数を決めたときの広い光の割合とマルチカラーの色") {
    GlowSettings s = counted_settings(300.0, 8, 0.5, 1.0);
    const auto plan = make_glow_plan(s, {800, 450}, false);
    const auto& p = plan.iris;
    CHECK(p.enabled && p.bands.empty());  // 全部くっきり: なめらかな帯は無い
    double last = 1.0;
    for (int lv = 0; lv < plan.main.levels() + 1; ++lv) {
        const auto w = iris_wide_scale(p, lv);
        CHECK(w[1] <= last + 1e-6 && w[1] >= 0.0f);
        last = w[1];
    }
    CHECK(near(iris_wide_scale(p, p.level)[1], 1.0, 0.2) && last < 0.01);
    // 芯は赤、外側は青
    s.tint.mode = TintMode::Multicolor;
    s.tint.gradient = {{0.0, {1.0, 0.0, 0.0}}, {1.0, {0.0, 0.0, 1.0}}};
    const auto c = make_glow_plan(s, {800, 450}, false).iris;
    CHECK(c.enabled && c.steps.size() >= 2);
    CHECK(c.steps.back().energy[0] < 1e-6f && c.steps.back().energy[2] > 0.0f);
    CHECK(c.steps.front().energy[0] > c.steps.back().energy[0]);
}

// ---- 細かい段での計算 (1.10.0) ----
namespace {
// プラグインと同じ決め方で、段ごとの光の元の範囲を作って計画する
IrisFine fine_of(const GlowPlan& plan, Size src, double limit = kFineMaxArea) {
    const PixelRect r = expand_rect(PixelRect{plan.margin.x, plan.margin.y, plan.margin.x + src.width, plan.margin.y + src.height}, 1, plan.canvas);
    const Size c0 = plan.main.pyramid.size.empty() ? plan.canvas : plan.main.pyramid.size[0];
    return make_iris_fine(plan, level_rects(plan.main.pyramid, plan.main.warp.stretched ? warp_rect(r, plan.main.warp, plan.canvas, c0) : r), r, limit);
}

// 1 辺ぶん: 大きさ n の輪の上で、光の元 a → 届く所 x の核の位置に、別の所の核が重ならない
bool axis_ok(int n, int s0, int s1, int o0, int o1, int neg, int pos, int e) {
    if (neg + pos + 1 > n || o1 - o0 > n) return false;
    for (int x : {o0, (o0 + o1) / 2, o1 - 1})
        for (int a = s0; a < s1; ++a) {
            const int d = x - a, m = ((d % n) + n) % n;
            const bool in_right = m <= pos, in_left = m >= n - neg;
            if (in_right && in_left) return false;
            const int got = in_right ? m : in_left ? m - n : 1 << 30;  // 輪の m に入っている核の位置
            if (std::abs(d) <= e ? got != d : got != 1 << 30) return false;
        }
    return true;
}
}  // namespace

TEST_CASE("iris: 細かい段の FFT は 512 の倍数で、折り返した光が重ならない") {
    int used = 0;
    for (Size src : {Size{1920, 1080}, Size{640, 360}, Size{300, 900}, Size{61, 40}, Size{3840, 2160}})
        for (bool object : {false, true})
            for (double r : {8.0, 50.0, 100.0, 330.0, 1200.0})
                for (double aspect : {1.0, 1.4, 0.3})
                    for (IrisDetail d : {IrisDetail::Half, IrisDetail::Full}) {
                        GlowSettings s = iris_settings(r, 5, 0.0, 12.0);
                        s.aspect = aspect;
                        s.angle_deg = 25.0;
                        s.iris.edge = 0.5;
                        s.iris.detail = d;
                        const auto plan = make_glow_plan(s, src, object);
                        const auto f = fine_of(plan, src);
                        if (!f.enabled) continue;
                        ++used;
                        CHECK(f.plan.nx == f.split_x * 512 && f.plan.ny == f.split_y * 512 && f.split_x >= 1 && f.split_x <= 8 && f.split_y <= 8);
                        CHECK(static_cast<double>(f.plan.nx) * f.plan.ny <= kFineMaxArea);
                        CHECK(f.level <= plan.iris.level && f.level >= (d == IrisDetail::Half ? 1 : 0));
                        CHECK(!f.canvas || (f.level == 0 && plan.main.warp.stretched && f.size == plan.canvas));
                        int ex = f.plan.extent, ey = f.plan.extent;
                        if (f.canvas) {
                            const float* b = plan.main.warp.b;
                            ex = static_cast<int>(std::ceil(std::hypot(static_cast<double>(b[0]), static_cast<double>(b[1])) * f.plan.reach)) + 2;
                            ey = static_cast<int>(std::ceil(std::hypot(static_cast<double>(b[2]), static_cast<double>(b[3])) * f.plan.reach)) + 2;
                        }
                        CHECK(axis_ok(f.plan.nx, f.source.x0, f.source.x1, f.out.x0, f.out.x1, f.left, f.right, ex));
                        CHECK(axis_ok(f.plan.ny, f.source.y0, f.source.y1, f.out.y0, f.out.y1, f.up, f.down, ey));
                        CHECK(f.whole == (f.left == ex && f.right == ex && f.up == ey && f.down == ey));
                        // 核は入れる範囲のすぐ外 (届く範囲より先) で 0
                        if (f.whole)
                            for (int k = -40; k <= 40; ++k) {
                                const double x = ex, y = ey * k / 40.0;
                                const auto v = iris_kernel_at(f.plan, f.map[0] * x + f.map[1] * y, f.map[2] * x + f.map[3] * y);
                                CHECK(v[0] == 0.0 && v[1] == 0.0 && v[2] == 0.0);
                            }
                    }
    CHECK(used > 100);
}

TEST_CASE("iris: フル解像度は、フル HD ならどの半径でも段 0。自動は何もしない") {
    for (double r : {20.0, 100.0, 400.0, 1000.0, 3000.0}) {
        GlowSettings s = iris_settings(r);
        s.iris.detail = IrisDetail::Full;
        const auto plan = make_glow_plan(s, {1920, 1080}, false);
        const auto f = fine_of(plan, {1920, 1080});
        CHECK(f.enabled && f.level == 0 && !f.canvas);
        s.iris.detail = IrisDetail::Auto;
        CHECK(!fine_of(make_glow_plan(s, {1920, 1080}, false), {1920, 1080}).enabled);
        // 自動の計画は、細かさの設定で変わらない
        const auto base = make_glow_plan(s, {1920, 1080}, false);
        CHECK(base.iris.level == plan.iris.level && base.iris.nx == plan.iris.nx && base.margin == plan.margin && base.iris.energy == plan.iris.energy);
    }
    // もともと段 0 で計算しているとき・メモリの上限が小さいときは、今までどおり
    GlowSettings s = iris_settings(20.0);
    s.iris.detail = IrisDetail::Full;
    CHECK(!fine_of(make_glow_plan(s, {200, 100}, false), {200, 100}).enabled);
    s.radius = 300.0;
    CHECK(!fine_of(make_glow_plan(s, {1920, 1080}, false), {1920, 1080}, 1000.0).enabled);
    // 今までの FFT に入らなかった大きい画像 (指数で描いていた) も、絞りの形にできる
    s.radius = 4.0;
    const auto big = make_glow_plan(s, {3840, 2160}, false);
    const auto f = fine_of(big, {3840, 2160});
    CHECK(!big.iris.enabled && f.enabled && f.level <= 1);
}

TEST_CASE("iris: 細かい段の核は、今の段の核と同じ光 (長さが 2^段の差 倍、合計は同じ)") {
    for (int count : {0, 6}) {
        GlowSettings s = iris_settings(260.0, 7, 0.2, 20.0);
        s.rgb_radius = {1.2, 1.0, 0.7};
        s.iris.edge = 0.6;
        s.iris.count = count;
        s.iris.detail = IrisDetail::Full;
        const auto plan = make_glow_plan(s, {1200, 700}, false);
        const auto f = fine_of(plan, {1200, 700});
        CHECK(f.enabled && f.level == 0 && plan.iris.level > 0);
        if (!f.enabled) continue;
        const double k = std::ldexp(1.0, plan.iris.level);
        for (double x = 3.3; x < 300.0; x *= 1.21) {
            const auto a = iris_kernel_at(plan.iris, x / k, 0.4 * x / k), b = iris_kernel_at(f.plan, x, 0.4 * x);
            for (std::size_t c = 0; c < 3; ++c) CHECK(near(a[c] / (k * k), b[c], 1e-5 * b[c] + 1e-15));
        }
        CHECK(f.plan.energy == plan.iris.energy && f.plan.mean_pos == plan.iris.mean_pos);
        const auto sum = kernel_sum(f.plan, f.plan.extent);
        for (std::size_t c = 0; c < 3; ++c) CHECK(near(sum[c], f.plan.energy[c], 0.003 * f.plan.energy[c]));
    }
    // キャンバスの上で計算するとき (縦横比): 面積の倍率を掛けると合計が合う
    GlowSettings s = iris_settings(90.0);
    s.aspect = 1.5;
    s.angle_deg = 30.0;
    s.iris.detail = IrisDetail::Full;
    const auto plan = make_glow_plan(s, {700, 500}, false);
    const auto f = fine_of(plan, {700, 500});
    CHECK(f.enabled && f.canvas && f.whole);
    double sum = 0.0;
    for (int y = -f.up; y <= f.down; ++y)
        for (int x = -f.left; x <= f.right; ++x)
            sum += iris_kernel_at(f.plan, static_cast<double>(f.map[0]) * x + static_cast<double>(f.map[1]) * y,
                                  static_cast<double>(f.map[2]) * x + static_cast<double>(f.map[3]) * y)[1] * f.density;
    CHECK(near(sum, f.plan.energy[1], 0.01 * f.plan.energy[1]));
}
