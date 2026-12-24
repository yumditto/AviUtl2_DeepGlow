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

std::vector<double> iris_sizes(double end, double core, int count, double spacing) {
    const int n = std::clamp(count, 1, kIrisMaxSteps);
    const double t = std::clamp(finite_or(spacing, 0.5), 0.0, 1.0);
    const double lo = std::min(core, end - 1.0);
    std::vector<double> s(static_cast<std::size_t>(n));
    for (int k = 1; k <= n; ++k) {
        const double even = static_cast<double>(k) / n;                                        // 等間隔 (いちばん外側 = 1)
        const double wide = n > 1 ? std::exp2((lo - end) * (n - k) / (n - 1)) : 1.0;           // 倍々 (lo 〜 end を等しい比で)
        s[static_cast<std::size_t>(k - 1)] = end + std::log2((1.0 - t) * even + t * wide);
    }
    return s;
}

namespace {

// 光の層の、色ごとの「いちばん外側」。帯 (段 i の光) は段の位置 i - 0.5 〜 i + 0.5 で、最後の段は半径の端数で短くする
struct Ends {
    std::array<int, 3> last{};      // 最後の段
    std::array<double, 3> s_end{};  // 最後の段の帯の終わり
    std::array<bool, 3> fade{};     // 最後の段の帯を短くするか
    double of(int i, std::size_t c) const { return (i == last[c] && fade[c]) ? s_end[c] : i + 0.5; }
};

Ends find_ends(const GlowLayer& layer, double s0, int start) {
    Ends r;
    for (std::size_t c = 0; c < 3; ++c) {
        const ExpLevels e = exp_levels(layer.channel_target[c], s0, std::max(layer.by_size, 1));
        r.last[c] = std::max(std::min(e.levels, layer.levels()) - 1, start);
        r.fade[c] = e.fade_band && r.last[c] > start;  // 縮めた段 (start) には下の段の光がまとめてあるので帯を縮めない
        r.s_end[c] = r.fade[c] ? e.real - 0.5 : r.last[c] + 0.5;
    }
    return r;
}

// ∫ 2^(q s) ds (a 〜 b)
double power_integral(double a, double b, double q) {
    if (!(b > a)) return 0.0;
    const double k = q * std::numbers::ln2, w = b - a;
    return std::fabs(k * w) < 1e-9 ? std::exp(k * a) * w : std::exp(k * a) * std::expm1(k * w) / k;
}

// 重なりの数を決めたときの光の並び (1.10.0)。光の量は割合 (合計 1) で持つ
struct Overlap {
    std::array<std::vector<double>, 3> smooth;  // 段ごとの、なめらかな分
    std::array<std::vector<double>, 3> s;       // 形ごとの大きさ (段の位置)
    std::array<std::vector<double>, 3> light;   // 形ごとの光の量
};

Overlap make_overlap(const Ends& ends, int levels, int start, const GlowSettings& g) {
    Overlap o;
    const double q = 2.0 - std::clamp(finite_or(g.falloff, 2.0), 0.25, 6.0);  // 光の量は大きさの q 乗に比例 (段の重みと同じ)
    for (std::size_t c = 0; c < 3; ++c) {
        auto& s = o.s[c];
        auto& light = o.light[c];
        s = iris_sizes(ends.s_end[c], start + 0.5, g.iris.count, g.iris.spacing);
        double total = 0.0;
        for (const double v : s) {
            light.push_back(std::exp2(q * (v - ends.s_end[c])));
            total += light.back();
        }
        for (double& v : light) v /= total;
        // なめらかな分: 形 k の光を、1 つ小さい形との間に広げる (いちばん小さい形は、光の芯まで)
        o.smooth[c].assign(static_cast<std::size_t>(levels), 0.0);
        for (std::size_t k = 0; k < s.size(); ++k) {
            const double a = k > 0 ? s[k - 1] : std::min(start - 0.5, s[0] - 1.0), b = s[k];
            const double all = power_integral(a, b, q);
            if (!(all > 0.0)) {
                o.smooth[c][static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(b)), start, ends.last[c]))] += light[k];
                continue;
            }
            for (int i = start; i <= ends.last[c]; ++i) {
                const double lo = i == start ? a : i - 0.5, hi = i == ends.last[c] ? b : i + 0.5;
                o.smooth[c][static_cast<std::size_t>(i)] += light[k] * power_integral(std::max(a, lo), std::min(b, hi), q) / all;
            }
        }
    }
    return o;
}

}  // namespace

IrisPlan make_iris_plan(const GlowLayer& layer, const GlowSettings& g, const QualityParams& q) {
    const IrisSettings& s = g.iris;
    const int n = layer.levels();
    if (n == 0 || static_cast<int>(layer.pyramid.size.size()) != n || static_cast<int>(layer.level_pos.size()) != n) return {};
    IrisPlan p = iris_form(s);
    const double rc = p.image ? std::min(s.image_reach, kIrisShapeMaxReach) : iris_circumradius(p.blades, p.roundness);

    const double s0 = q.level_sigma0;
    const int start = std::clamp(layer.start_level, 0, n - 1);
    const Ends ends = find_ends(layer, s0, start);
    auto has_light = [&](int i) {
        const auto& w = layer.weights_rgb[static_cast<std::size_t>(i)];
        return w[0] > 0.0f || w[1] > 0.0f || w[2] > 0.0f;
    };

    // 段 jj から外の光が届く距離 (段 jj の px)。光が無ければ 0
    auto reach_from = [&](int jj) {
        double s1 = -1e9;
        for (int i = jj; i < n; ++i) {
            if (!has_light(i)) continue;
            for (std::size_t c = 0; c < 3; ++c)
                if (layer.weights_rgb[static_cast<std::size_t>(i)][c] > 0.0f) s1 = std::max(s1, ends.of(i, c));
        }
        return s1 < -1e8 ? 0.0 : 2.0 * s0 * std::exp2(s1 - jj) * rc;
    };

    // FFT をする段 j: 段 j の大きさ + 核の届く範囲が FFT の上限に入る段のうち、いちばん細かい段
    const int cap = iris_fft_cap(g.quality);
    int j = -1, extent = 0, need_x = 0, need_y = 0;
    for (int jj = start; jj < n; ++jj) {
        const double reach = reach_from(jj);
        if (!(reach > 0.0)) break;  // 段 jj から外に光が無い
        const int ext = static_cast<int>(std::ceil(reach)) + 2;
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
    const bool fits = j >= 0;
    if (!fits) {
        // 今までの FFT には入らない (半径のわりに画像がとても大きい)。細かく計算する設定なら、もっと大きい FFT があるので
        // (make_iris_fine)、光の分け方だけ決めておく
        if (s.detail == IrisDetail::Auto) return p;
        j = std::min(std::max(start, 1), n - 1);
        if (!(reach_from(j) > 0.0)) return p;
        extent = static_cast<int>(std::ceil(reach_from(j))) + 2;
    } else {
        p.nx = pow2_at_least(need_x);
        p.ny = pow2_at_least(need_y);
        p.log2x = log2_of(p.nx);
        p.log2y = log2_of(p.ny);
    }
    p.level = j;
    p.size = layer.pyramid.size[static_cast<std::size_t>(j)];
    p.extent = extent;
    p.reach = reach_from(j);

    const double inv_pi_ln4 = 1.0 / (kPi * std::log(4.0));
    const double edge = std::clamp(finite_or(s.edge, 0.0), 0.0, 1.0);
    const bool counted = s.count > 0;  // 重なりの数を決めた (1.10.0)
    // 数を決めたとき、くっきりした形は帯ではなく steps に入れる
    p.edge = counted ? 0.0f : static_cast<float>(edge);
    Overlap overlap;
    if (counted) overlap = make_overlap(ends, n, start, g);
    std::array<double, 3> total{}, pos_sum{};
    for (int i = j; i < n && static_cast<int>(p.bands.size()) < kIrisMaxBands; ++i) {
        if (!has_light(i)) continue;
        const auto ui = static_cast<std::size_t>(i);
        const Rgb tint = tint_at(g.tint, layer.level_pos[ui]);
        const std::array<double, 3> color{tint.r, tint.g, tint.b};
        IrisBand b;
        b.level = i;
        b.pos = layer.level_pos[ui];
        const double s_lo = i - 0.5;
        b.rho0 = static_cast<float>(2.0 * s0 * std::exp2(s_lo - j));
        for (std::size_t c = 0; c < 3; ++c) {
            const double e = counted ? (1.0 - edge) * layer.channel_light[c] * color[c] * overlap.smooth[c][ui] : layer.weights_rgb[ui][c];
            const double s_hi = ends.of(i, c);
            const double rho1 = 2.0 * s0 * std::exp2(s_hi - j);
            const double width = s_hi - s_lo;
            b.energy[c] = static_cast<float>(e);
            b.inv_rho1_sq[c] = static_cast<float>(1.0 / (rho1 * rho1));
            const bool lit = e > 0.0 && width > 1e-9;
            const double k = counted ? 0.0 : edge;
            b.density[c] = lit ? static_cast<float>((1.0 - k) * e / width * inv_pi_ln4) : 0.0f;
            b.flat[c] = (lit && k > 0.0) ? static_cast<float>(k * e / (kPi * rho1 * rho1)) : 0.0f;
            total[c] += e;
            pos_sum[c] += e * b.pos;
        }
        if (counted && !(b.energy[0] > 0.0f || b.energy[1] > 0.0f || b.energy[2] > 0.0f)) continue;
        p.bands.push_back(b);
    }
    if (counted) {
        const double real_last = std::max(std::log2(std::max(layer.target, 1e-9) / s0), 1e-6);  // level_pos と同じ決め方
        std::vector<std::array<double, 3>> inner(static_cast<std::size_t>(j));
        const int num = std::clamp(s.count, 1, kIrisMaxSteps);
        if (edge > 0.0) p.steps.resize(static_cast<std::size_t>(num));
        for (std::size_t c = 0; c < 3; ++c) {
            for (int i = start; i < j; ++i) {
                const auto ui = static_cast<std::size_t>(i);
                const Rgb t = tint_at(g.tint, layer.level_pos[ui]);
                inner[ui][c] = (1.0 - edge) * layer.channel_light[c] * (c == 0 ? t.r : c == 1 ? t.g : t.b) * overlap.smooth[c][ui];
            }
            for (std::size_t k = 0; k < p.steps.size(); ++k) {
                IrisStep& st = p.steps[k];
                const double sk = std::max(overlap.s[c][k], start - 1.5);  // 画素より小さい形は、画素くらいの大きさにする
                const double pos = std::clamp((overlap.s[c][k] - 0.5) / real_last, 0.0, 1.0);
                const Rgb t = tint_at(g.tint, pos);
                const double e = edge * layer.channel_light[c] * (c == 0 ? t.r : c == 1 ? t.g : t.b) * overlap.light[c][k];
                // 段 j の画素より小さい形は、同じ広がり (σ = 大きさ / 2) のガウスの段で作る。j - 1 〜 j の間で少しずつ切り替える
                const double f = j > start ? std::clamp(sk - (j - 1), 0.0, 1.0) : 1.0;
                if (f < 1.0) {
                    const double x = std::clamp(sk, static_cast<double>(start), j - 1.0);
                    const int i0 = std::min(static_cast<int>(x), j - 1);
                    const double u = x - i0;
                    inner[static_cast<std::size_t>(i0)][c] += (1.0 - f) * (1.0 - u) * e;
                    if (u > 0.0) inner[static_cast<std::size_t>(i0) + 1][c] += (1.0 - f) * u * e;
                }
                const double rho = 2.0 * s0 * std::exp2(sk - j);
                st.s[c] = overlap.s[c][k];
                st.inv_rho_sq[c] = static_cast<float>(1.0 / (rho * rho));
                st.value[c] = static_cast<float>(f * e / (kPi * rho * rho));
                st.energy[c] = static_cast<float>(f * e);
                total[c] += f * e;
                pos_sum[c] += f * e * pos;
            }
        }
        // FFT で作る分が無い形は渡さない
        std::erase_if(p.steps, [](const IrisStep& st) { return !(st.energy[0] > 0.0f || st.energy[1] > 0.0f || st.energy[2] > 0.0f); });
        p.inner.resize(inner.size());
        for (std::size_t i = 0; i < inner.size(); ++i)
            for (std::size_t c = 0; c < 3; ++c) p.inner[i][c] = static_cast<float>(inner[i][c]);
    }
    for (std::size_t c = 0; c < 3; ++c) {
        p.energy[c] = static_cast<float>(total[c]);
        p.mean_pos[c] = total[c] > 0.0 ? static_cast<float>(pos_sum[c] / total[c]) : 0.0f;
    }
    p.enabled = fits && !(p.bands.empty() && p.steps.empty()) && (total[0] > 0.0 || total[1] > 0.0 || total[2] > 0.0);
    return p;
}

IrisPlan rescale_iris(const IrisPlan& p, int level) {
    IrisPlan r = p;
    const float k = std::ldexp(1.0f, p.level - level), area = 1.0f / (k * k);  // 長さは k 倍、面積あたりの値は 1 / k² 倍
    r.level = level;
    r.reach = p.reach * k;
    r.extent = static_cast<int>(std::ceil(r.reach)) + 2;
    r.nx = r.ny = r.log2x = r.log2y = 0;
    for (auto& b : r.bands) {
        b.rho0 *= k;
        for (std::size_t c = 0; c < 3; ++c) {
            b.inv_rho1_sq[c] *= area;
            b.flat[c] *= area;
        }
    }
    for (auto& st : r.steps)
        for (std::size_t c = 0; c < 3; ++c) {
            st.inv_rho_sq[c] *= area;
            st.value[c] *= area;
        }
    return r;
}

namespace {

// FFT の 1 辺。光の元 s0 〜 s1、画像 0 〜 size、核の届く範囲 e から、光の届く所 o0 〜 o1 と、核の入れる所 (-neg 〜 +pos)、
// 折り返した光が重ならない大きさを決める。
//   光の元 a と届く所 x の組は d = x - a が -(s1 - 1 - o0) 〜 (o1 - 1 - x0) の中。大きさ N の輪の上で、d と d ± N の両方が
//   核の中に入らなければよい
struct FineAxis {
    int o0 = 0, o1 = 0, neg = 0, pos = 0, split = 0;
};
FineAxis fine_axis(int size, int s0, int s1, int e) {
    FineAxis a;
    a.o0 = std::max(0, s0 - e);
    a.o1 = std::min(size, s1 + e);
    const int back = s1 - 1 - a.o0, ahead = a.o1 - 1 - s0;
    a.neg = std::min(e, back);
    a.pos = std::min(e, ahead);
    const int need = std::max(back + a.pos, ahead + a.neg) + 1;
    a.split = (need + kFineBlock - 1) / kFineBlock;
    return a;
}

}  // namespace

IrisFine make_iris_fine(const GlowPlan& plan, const std::vector<PixelRect>& main_rects, const PixelRect& canvas_rect, double area_limit) {
    const IrisPlan& base = plan.iris;
    const GlowLayer& layer = plan.main;
    const int n = layer.levels();
    if (plan.iris_detail == IrisDetail::Auto || (base.bands.empty() && base.steps.empty()) || n == 0 ||
        static_cast<int>(main_rects.size()) != n || base.level >= n)
        return {};
    const auto fit = [&](int level, bool canvas) {
        IrisFine f;
        f.level = level;
        f.canvas = canvas;
        f.size = canvas ? plan.canvas : layer.pyramid.size[static_cast<std::size_t>(level)];
        f.source = expand_rect(canvas ? canvas_rect : main_rects[static_cast<std::size_t>(level)], 0, f.size);
        if (f.source.empty()) return f;
        f.plan = rescale_iris(base, level);
        f.plan.size = f.size;
        int ex = f.plan.extent, ey = f.plan.extent;
        if (canvas) {
            // 作業空間で半径 reach の円は、キャンバスでは B の行の長さだけ x / y へ広がる
            const float *a = layer.warp.a, *b = layer.warp.b;
            ex = static_cast<int>(std::ceil(std::hypot(static_cast<double>(b[0]), static_cast<double>(b[1])) * f.plan.reach)) + 2;
            ey = static_cast<int>(std::ceil(std::hypot(static_cast<double>(b[2]), static_cast<double>(b[3])) * f.plan.reach)) + 2;
            std::copy(a, a + 4, f.map);
            f.density = std::fabs(static_cast<double>(a[0]) * a[3] - static_cast<double>(a[1]) * a[2]);
        }
        const FineAxis x = fine_axis(f.size.width, f.source.x0, f.source.x1, ex), y = fine_axis(f.size.height, f.source.y0, f.source.y1, ey);
        f.split_x = x.split;
        f.split_y = y.split;
        f.plan.nx = x.split * kFineBlock;
        f.plan.ny = y.split * kFineBlock;
        f.out = {x.o0, y.o0, x.o1, y.o1};
        f.left = x.neg;
        f.right = x.pos;
        f.up = y.neg;
        f.down = y.pos;
        f.whole = x.neg == ex && x.pos == ex && y.neg == ey && y.pos == ey;
        f.enabled = f.plan.enabled = x.split <= kFineMaxSplit && y.split <= kFineMaxSplit &&
                                     static_cast<double>(f.plan.nx) * f.plan.ny <= area_limit;
        return f;
    };
    const int start = std::clamp(layer.start_level, 0, n - 1);
    for (int level = std::max(start, plan.iris_detail == IrisDetail::Half ? 1 : 0); level <= base.level; ++level) {
        if (level == 0 && layer.warp.stretched)
            if (const IrisFine f = fit(level, true); f.enabled) return f;
        if (level == base.level && base.enabled) break;  // 今と同じ段
        if (const IrisFine f = fit(level, false); f.enabled) return f;
    }
    return {};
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
    for (const auto& st : p.steps)
        for (std::size_t c = 0; c < 3; ++c)
            if (r * r * st.inv_rho_sq[c] < 1.0) k[c] += st.value[c];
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
    if (!p.steps.empty()) {
        const double r = iris_norm(p, dx, dy);
        for (const auto& st : p.steps)
            for (std::size_t c = 0; c < 3; ++c)
                if (st.value[c] > 0.0f && std::fabs(r - 1.0 / std::sqrt(static_cast<double>(st.inv_rho_sq[c]))) < kIrisEdgeBand) fine = true;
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
    for (const auto& st : p.steps)
        for (std::size_t c = 0; c < 3; ++c)
            k[c] += iris_shape_at(shape, turn, r * std::sqrt(static_cast<double>(st.inv_rho_sq[c]))).value * st.value[c];
    return k;
}

std::array<float, 3> iris_wide_scale(const IrisPlan& p, int wide_level) {
    std::array<double, 3> part{};
    for (const auto& b : p.bands)
        if (b.level >= wide_level)
            for (std::size_t c = 0; c < 3; ++c) part[c] += b.energy[c];
    // 自動のとき段 i の形は段の位置 i + 0.5。数を決めた形も同じ数え方で、間の大きさなら途中の割合にする
    for (const auto& st : p.steps)
        for (std::size_t c = 0; c < 3; ++c) part[c] += st.energy[c] * std::clamp(st.s[c] - (wide_level - 0.5), 0.0, 1.0);
    std::array<float, 3> out{};
    // 輪郭のくっきりは帯ごとの光の量を変えないので、そのまま
    for (std::size_t c = 0; c < 3; ++c) out[c] = p.energy[c] > 0.0f ? static_cast<float>(part[c] / p.energy[c]) : 0.0f;
    return out;
}

}  // namespace deepglow
