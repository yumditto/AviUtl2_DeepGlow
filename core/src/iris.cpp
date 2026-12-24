// 絞り (アイリス。1.5.0) の計画。式の説明は glow_plan.hpp の IrisPlan。シェーダは iris.hlsl
#include <algorithm>
#include <cmath>
#include <numbers>

#include "deepglow/glow_plan.hpp"

namespace deepglow {

namespace {

constexpr double kPi = std::numbers::pi;

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

int clamp_blades(int n) { return std::clamp(n, 3, 16); }

double clamp_roundness(double t) { return std::clamp(finite_or(t, 0.0), 0.0, 1.0); }

int pow2_at_least(int v) {
    int n = 1;
    while (n < v) n <<= 1;
    return n;
}

int log2_of(int n) {
    int k = 0;
    while ((1 << k) < n) ++k;
    return k;
}

}  // namespace

int iris_fft_cap(Quality q) { return q == Quality::Low ? 512 : 1024; }

double iris_circumradius(int blades, double roundness) {
    // 形の縁までの距離 (外接円の半径 1): b(ψ) = (1 - t) a / cos ψ + t (a = cos(π/n), |ψ| ≤ π/n)。
    // 面積 = n/2 ∫ b² dψ を式で求め、面積が π になる倍率 (外接円の半径) を返す
    const int n = clamp_blades(blades);
    const double t = clamp_roundness(roundness);
    const double h = kPi / n, a = std::cos(h), u = 1.0 - t;
    const double sec_int = 2.0 * std::log(1.0 / std::cos(h) + std::tan(h));  // ∫ sec ψ dψ
    const double area = 0.5 * n * (u * u * a * a * 2.0 * std::tan(h) + 2.0 * u * t * a * sec_int + t * t * 2.0 * h);
    return std::sqrt(kPi / std::max(area, 1e-9));
}

double iris_reach(const IrisSettings& s) {
    // いちばん外側の絞り ρ = √2 × 半径 (等面積の円の半径)。いちばん遠いのは形の角 (× 外接円の半径)
    if (s.image_reach > 0.0) return std::sqrt(2.0) * std::min(s.image_reach, kIrisShapeMaxReach);
    return std::sqrt(2.0) * iris_circumradius(s.blades, s.roundness);
}

IrisPlan iris_form(const IrisSettings& s) {
    IrisPlan p;
    p.blades = clamp_blades(s.blades);
    p.roundness = static_cast<float>(clamp_roundness(s.roundness));
    p.sector = static_cast<float>(2.0 * kPi / p.blades);
    p.apothem = static_cast<float>(std::cos(kPi / p.blades));
    p.image = s.image_reach > 0.0;
    double phase = std::fmod((p.image ? 0.0 : -0.5 * kPi) + finite_or(s.rotation_deg, 0.0) * kPi / 180.0, 2.0 * kPi);
    if (phase < 0.0) phase += 2.0 * kPi;
    p.phase = static_cast<float>(phase);
    const double rc = p.image ? std::min(s.image_reach, kIrisShapeMaxReach) : iris_circumradius(p.blades, p.roundness);
    p.shape_scale = static_cast<float>(1.0 / rc);
    return p;
}

double iris_view_radius(const IrisPlan& form, Size canvas) {
    return std::max(0.45 * std::min(canvas.width, canvas.height) * form.shape_scale, 0.5);
}

IrisPlan make_iris_plan(const GlowLayer& layer, const IrisSettings& s, const QualityParams& q, Quality quality) {
    const int n = layer.levels();
    if (n == 0 || static_cast<int>(layer.pyramid.size.size()) != n || static_cast<int>(layer.level_pos.size()) != n) return {};
    IrisPlan p = iris_form(s);
    const double rc = p.image ? std::min(s.image_reach, kIrisShapeMaxReach) : iris_circumradius(p.blades, p.roundness);

    // 色ごとの段数と、最後の段の帯の終わり (段の位置 s)
    const double s0 = q.level_sigma0;
    const int start = std::clamp(layer.start_level, 0, n - 1);
    std::array<int, 3> last{};
    std::array<double, 3> s_end{};
    std::array<bool, 3> fade{};
    for (std::size_t c = 0; c < 3; ++c) {
        const ExpLevels e = exp_levels(layer.channel_target[c], s0, std::max(layer.by_size, 1));
        last[c] = std::min(e.levels, n) - 1;
        fade[c] = e.fade_band && last[c] > start;  // 縮めた段 (start) には下の段の光がまとめてあるので帯を縮めない
        s_end[c] = fade[c] ? e.real - 0.5 : last[c] + 0.5;
    }
    auto band_end = [&](int i, std::size_t c) { return (i == last[c] && fade[c]) ? s_end[c] : i + 0.5; };
    auto has_light = [&](int i) {
        const auto& w = layer.weights_rgb[static_cast<std::size_t>(i)];
        return w[0] > 0.0f || w[1] > 0.0f || w[2] > 0.0f;
    };

    // FFT をする段 j: 段 j の大きさ + 核の届く範囲が FFT の上限に入る段のうち、いちばん細かい段
    const int cap = iris_fft_cap(quality);
    int j = -1, extent = 0, need_x = 0, need_y = 0;
    for (int jj = start; jj < n; ++jj) {
        double s1 = -1e9;
        for (int i = jj; i < n; ++i) {
            if (!has_light(i)) continue;
            for (std::size_t c = 0; c < 3; ++c)
                if (layer.weights_rgb[static_cast<std::size_t>(i)][c] > 0.0f) s1 = std::max(s1, band_end(i, c));
        }
        if (s1 < -1e8) break;  // 段 jj から外に光が無い
        const double r1 = 2.0 * s0 * std::exp2(s1 - jj);
        const int ext = static_cast<int>(std::ceil(r1 * rc)) + 2;
        const Size m = layer.pyramid.size[static_cast<std::size_t>(jj)];
        const int nk = 2 * ext + 1;
        if (std::max(m.width + ext, nk) <= cap && std::max(m.height + ext, nk) <= cap) {
            j = jj;
            extent = ext;
            need_x = std::max({m.width + ext, nk, 16});
            need_y = std::max({m.height + ext, nk, 16});
            break;
        }
    }
    if (j < 0) return p;

    p.level = j;
    p.size = layer.pyramid.size[static_cast<std::size_t>(j)];
    p.extent = extent;
    p.nx = pow2_at_least(need_x);
    p.ny = pow2_at_least(need_y);
    p.log2x = log2_of(p.nx);
    p.log2y = log2_of(p.ny);

    const double inv_pi_ln4 = 1.0 / (kPi * std::log(4.0));
    const double edge = std::clamp(finite_or(s.edge, 0.0), 0.0, 1.0);
    p.edge = static_cast<float>(edge);
    std::array<double, 3> total{}, pos_sum{};
    for (int i = j; i < n && static_cast<int>(p.bands.size()) < kIrisMaxBands; ++i) {
        if (!has_light(i)) continue;
        const auto ui = static_cast<std::size_t>(i);
        IrisBand b;
        b.level = i;
        b.pos = layer.level_pos[ui];
        const double s_lo = i - 0.5;
        b.rho0 = static_cast<float>(2.0 * s0 * std::exp2(s_lo - j));
        for (std::size_t c = 0; c < 3; ++c) {
            const double e = layer.weights_rgb[ui][c];
            const double s_hi = band_end(i, c);
            const double rho1 = 2.0 * s0 * std::exp2(s_hi - j);
            const double width = s_hi - s_lo;
            b.energy[c] = static_cast<float>(e);
            b.inv_rho1_sq[c] = static_cast<float>(1.0 / (rho1 * rho1));
            const bool lit = e > 0.0 && width > 1e-9;
            b.density[c] = lit ? static_cast<float>((1.0 - edge) * e / width * inv_pi_ln4) : 0.0f;
            b.flat[c] = (lit && edge > 0.0) ? static_cast<float>(edge * e / (kPi * rho1 * rho1)) : 0.0f;
            total[c] += e;
            pos_sum[c] += e * b.pos;
        }
        p.bands.push_back(b);
    }
    for (std::size_t c = 0; c < 3; ++c) {
        p.energy[c] = static_cast<float>(total[c]);
        p.mean_pos[c] = total[c] > 0.0 ? static_cast<float>(pos_sum[c] / total[c]) : 0.0f;
    }
    p.enabled = !p.bands.empty() && (total[0] > 0.0 || total[1] > 0.0 || total[2] > 0.0);
    return p;
}

double iris_norm(const IrisPlan& p, double x, double y) {
    const double r = std::hypot(x, y);
    if (!(r > 0.0)) return 0.0;
    double u = (std::atan2(y, x) - p.phase) / p.sector;
    u -= std::floor(u);
    const double psi = (u - 0.5) * p.sector;
    const double b = (1.0 - p.roundness) * p.apothem / std::cos(psi) + p.roundness;
    return r * p.shape_scale / b;
}

std::array<double, 3> iris_kernel_at(const IrisPlan& p, double x, double y) {
    const double r = iris_norm(p, x, y);
    std::array<double, 3> k{0.0, 0.0, 0.0};
    for (const auto& b : p.bands) {
        const double m = std::max(static_cast<double>(b.rho0), r);
        const double inv = 1.0 / (m * m);
        for (std::size_t c = 0; c < 3; ++c) {
            k[c] += std::max(inv - b.inv_rho1_sq[c], 0.0) * b.density[c];
            if (p.edge > 0.0f && r * r * b.inv_rho1_sq[c] < 1.0) k[c] += b.flat[c];  // r < ρ1
        }
    }
    return k;
}

std::array<double, 3> iris_kernel_pixel(const IrisPlan& p, int dx, int dy) {
    bool fine = std::hypot(dx, dy) < kIrisSuperRadius;
    if (p.edge > 0.0f) {
        const double r = iris_norm(p, dx, dy);
        for (const auto& b : p.bands)
            for (std::size_t c = 0; c < 3; ++c)
                if (b.flat[c] > 0.0f && std::fabs(r - 1.0 / std::sqrt(static_cast<double>(b.inv_rho1_sq[c]))) < kIrisEdgeBand) fine = true;
    }
    if (!fine) return iris_kernel_at(p, dx, dy);
    std::array<double, 3> k{0.0, 0.0, 0.0};
    for (int a = 0; a < 4; ++a)
        for (int b = 0; b < 4; ++b) {
            const auto v = iris_kernel_at(p, dx + (b + 0.5) / 4.0 - 0.5, dy + (a + 0.5) / 4.0 - 0.5);
            for (std::size_t c = 0; c < 3; ++c) k[c] += v[c] / 16.0;
        }
    return k;
}

std::array<double, 3> iris_image_kernel_at(const IrisPlan& p, const IrisShape& shape, double x, double y) {
    const double r = std::hypot(x, y) * p.shape_scale;  // ÷ ρ で表の位置 (いちばん遠い所 = 1)
    const double turn = r > 0.0 ? (std::atan2(y, x) - p.phase) / (2.0 * kPi) : 0.0;
    std::array<double, 3> k{0.0, 0.0, 0.0};
    for (const auto& b : p.bands) {
        const double in = iris_shape_at(shape, turn, r / b.rho0).mean / (static_cast<double>(b.rho0) * b.rho0);
        for (std::size_t c = 0; c < 3; ++c) {
            const double inv = b.inv_rho1_sq[c];
            const auto out = iris_shape_at(shape, turn, r * std::sqrt(inv));
            k[c] += std::max(in - out.mean * inv, 0.0) * b.density[c] + out.value * b.flat[c];
        }
    }
    return k;
}

std::array<float, 3> iris_wide_scale(const IrisPlan& p, int wide_level) {
    std::array<double, 3> part{};
    for (const auto& b : p.bands)
        if (b.level >= wide_level)
            for (std::size_t c = 0; c < 3; ++c) part[c] += b.energy[c];
    std::array<float, 3> out{};
    // 輪郭のくっきりは帯ごとの光の量を変えないので、そのまま
    for (std::size_t c = 0; c < 3; ++c) out[c] = p.energy[c] > 0.0f ? static_cast<float>(part[c] / p.energy[c]) : 0.0f;
    return out;
}

}  // namespace deepglow
