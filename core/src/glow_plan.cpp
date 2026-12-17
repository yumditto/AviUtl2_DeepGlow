#include "deepglow/glow_plan.hpp"

#include <array>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace deepglow {

QualityParams quality_params(Quality q) {
    switch (q) {
        case Quality::Low: return {0.8, 2, false, false, 1.0};
        case Quality::High: return {1.5, 5, true, true, 1.7};
        case Quality::Standard:
        default: return {1.0, 3, true, true, 1.25};
    }
}

void aspect_axes(double aspect, double& kx, double& ky) {
    const double e = std::clamp(std::isfinite(aspect) ? aspect : 1.0, 0.0, 2.0) - 1.0;  // -1〜1
    const double k = std::exp2(-kAspectStops * std::fabs(e));
    kx = e < 0.0 ? k : 1.0;
    ky = e > 0.0 ? k : 1.0;
}

namespace {

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

int round_up(int v, int align) { return (v + align - 1) / align * align; }

struct LayerInput {
    double radius = 0.0;  // 長い方向の半径 (キャンバスの px)
    double kx = 1.0, ky = 1.0;
    double angle_deg = 0.0;
    GlowMode mode = GlowMode::Exponential;
    double falloff = 2.0;
    double gain = kBaseGain;  // 指数の 1 段あたりの重み
    int downsample = 0;
    std::array<double, 3> rgb_radius{1.0, 1.0, 1.0};  // R/G/B の半径倍率
    const TintSettings* tint = nullptr;               // 乗算・マルチカラーのティント (段ごとの色)
};

// 段 i に掛ける色 (乗算・マルチカラー)。position = 段の位置 (0 = 芯, 1 = いちばん外側)
Rgb level_tint(const TintSettings* tint, double position) {
    if (!tint) return {1.0, 1.0, 1.0};
    Rgb c{1.0, 1.0, 1.0};
    if (tint->mode == TintMode::Multiply) c = tint->color;
    else if (tint->mode == TintMode::Multicolor) c = sample_gradient(tint->gradient, position);
    else return c;
    const double k = std::clamp(std::isfinite(tint->strength) ? tint->strength : 1.0, 0.0, 1.0);
    return {1.0 + (c.r - 1.0) * k, 1.0 + (c.g - 1.0) * k, 1.0 + (c.b - 1.0) * k};
}

// 段ごとの重み (作業空間の半径 target_sigma = 最後の段の σ)
std::vector<double> level_weights(const LayerInput& in, double target, double sigma0, int by_size) {
    std::vector<double> w;
    if (in.mode == GlowMode::Gaussian) {
        // σ = target のガウスを、隣り合う 2 段の混ぜ合わせで作る
        const double f = std::log2(std::max(target, 1e-9) / sigma0);
        if (f <= 0.0) {
            w = {std::clamp(target / sigma0, 0.0, 1.0)};
        } else {
            const int i0 = static_cast<int>(std::floor(f));
            const double t = f - i0;
            if (i0 + 1 >= by_size) {
                w.assign(static_cast<std::size_t>(by_size), 0.0);
                w.back() = 1.0;
            } else {
                w.assign(static_cast<std::size_t>(i0 + 2), 0.0);
                w[static_cast<std::size_t>(i0)] = 1.0 - t;
                w[static_cast<std::size_t>(i0 + 1)] = t;
            }
        }
        while (w.size() > 1 && w.back() <= 0.0) w.pop_back();  // 端数 0 の段は作らない
        for (double& v : w) v *= kGaussGain;
        return w;
    }
    const double real_levels = std::log2(std::max(target, 1e-9) / sigma0) + 1.0;
    int levels = 1;
    double last_fade = 1.0;
    if (real_levels <= 1.0) {
        last_fade = std::clamp(target / sigma0, 0.0, 1.0);  // 段 0 のぼけ幅より小さい半径は薄くする
    } else {
        levels = static_cast<int>(std::ceil(real_levels - 1e-9));
        last_fade = real_levels - static_cast<double>(levels - 1);
        if (levels > by_size) {
            levels = by_size;
            last_fade = 1.0;
        }
    }
    const double p = std::clamp(finite_or(in.falloff, 2.0), 0.25, 6.0);
    w.resize(static_cast<std::size_t>(levels));
    for (int i = 0; i < levels; ++i) w[static_cast<std::size_t>(i)] = std::pow(2.0, i * (2.0 - p)) * in.gain;
    w.back() *= last_fade;
    return w;
}

GlowLayer build_layer(const LayerInput& in, Size canvas, const QualityParams& q) {
    GlowLayer layer;
    if (!(in.radius > 0.0) || canvas.width <= 0 || canvas.height <= 0) return layer;
    Warp& w = layer.warp;
    const double kx = std::clamp(in.kx, 1.0 / kMaxWarpTaps, 1.0);
    const double ky = std::clamp(in.ky, 1.0 / kMaxWarpTaps, 1.0);
    const double m = std::min(kx, ky);

    // 作業空間の (揃える前の) 大きさと変換
    Size raw = canvas;
    if (std::fabs(kx - ky) > 1e-9) {
        const double sx = m / kx, sy = m / ky;  // 作業空間で縮める率 (どちらも 1 以下、片方は 1)
        const double th = finite_or(in.angle_deg, 0.0) * std::numbers::pi / 180.0;
        const double c = std::cos(th), sn = std::sin(th);
        // A = S R(-θ)、B = A^-1 = R(θ) S^-1
        const double a00 = sx * c, a01 = sx * sn, a10 = -sy * sn, a11 = sy * c;
        const double b00 = c / sx, b01 = -sn / sy, b10 = sn / sx, b11 = c / sy;
        w.stretched = true;
        const double av[4] = {a00, a01, a10, a11}, bv[4] = {b00, b01, b10, b11};
        for (int i = 0; i < 4; ++i) {
            w.a[i] = static_cast<float>(av[i]);
            w.b[i] = static_cast<float>(bv[i]);
        }
        const double hx = (std::fabs(a00) * canvas.width + std::fabs(a01) * canvas.height) * 0.5;
        const double hy = (std::fabs(a10) * canvas.width + std::fabs(a11) * canvas.height) * 0.5;
        raw = {std::max(1, static_cast<int>(std::ceil(2.0 * hx - 1e-6))), std::max(1, static_cast<int>(std::ceil(2.0 * hy - 1e-6)))};
        // 作業空間の 1 画素はキャンバスで「B の列ベクトル」の範囲を覆う (短い方は必ず 1px)
        const bool x_major = sx <= sy;
        const double major = x_major ? 1.0 / sx : 1.0 / sy;
        const double dir_x = x_major ? b00 : b01, dir_y = x_major ? b10 : b11;
        w.taps = std::clamp(static_cast<int>(std::ceil(major - 1e-9)), 1, kMaxWarpTaps);
        w.step[0] = static_cast<float>(dir_x / w.taps);
        w.step[1] = static_cast<float>(dir_y / w.taps);
    }

    // 段と重み。R/G/B の半径倍率ごとに段の重みを求め、いちばん多い段数に揃える
    const int by_size = pyramid_levels(1e300, raw, 1.0);
    const double target = in.radius * m * 0.5;  // いちばん外側の段の σ (作業空間の px)
    std::vector<double> wt = level_weights(in, target, q.level_sigma0, by_size);
    std::array<std::vector<double>, 3> wc;
    std::size_t n = wt.size();
    for (int c = 0; c < 3; ++c) {
        const double mult = std::clamp(finite_or(in.rgb_radius[static_cast<std::size_t>(c)], 1.0), 0.0, 8.0);
        wc[static_cast<std::size_t>(c)] = level_weights(in, target * mult, q.level_sigma0, by_size);
        n = std::max(n, wc[static_cast<std::size_t>(c)].size());
    }
    const int levels = static_cast<int>(n);

    // 大きさを 2^(段数-1) の倍数 (最低 2 の倍数) に揃える。キャンバス中心は作業空間の画素の境目に来る
    const int align = std::max(2, 1 << (levels - 1));
    w.work = {round_up(raw.width, align), round_up(raw.height, align)};
    if (w.stretched) {
        w.origin[0] = static_cast<float>(w.work.width / 2);
        w.origin[1] = static_cast<float>(w.work.height / 2);
    } else {
        // 写すだけ: キャンバスを整数の位置に置く (余りは左上を少なく)
        const int pad_x = (w.work.width - canvas.width) / 2, pad_y = (w.work.height - canvas.height) / 2;
        w.origin[0] = static_cast<float>(canvas.width * 0.5 + pad_x);
        w.origin[1] = static_cast<float>(canvas.height * 0.5 + pad_y);
    }

    // ダウンサンプリング: 下の段の重みを start_level の段にまとめる (光の総量は変えない)
    layer.start_level = std::clamp(in.downsample, 0, levels - 1);
    auto fold = [&](std::vector<double>& v) {
        v.resize(n, 0.0);
        for (int i = 0; i < layer.start_level; ++i) {
            v[static_cast<std::size_t>(layer.start_level)] += v[static_cast<std::size_t>(i)];
            v[static_cast<std::size_t>(i)] = 0.0;
        }
    };
    {
        std::vector<double> mono = wt;
        const int s0 = std::min(layer.start_level, static_cast<int>(mono.size()) - 1);
        for (int i = 0; i < s0; ++i) {
            mono[static_cast<std::size_t>(s0)] += mono[static_cast<std::size_t>(i)];
            mono[static_cast<std::size_t>(i)] = 0.0;
        }
        layer.weights.reserve(mono.size());
        for (double v : mono) layer.weights.push_back(static_cast<float>(v));
    }
    for (auto& v : wc) fold(v);

    // 段ごとの色 (ティント)。段の位置は半径から求めた実数の段数で 0〜1 に (半径を動かしても色が飛ばない)
    const double real_last = std::max(std::log2(std::max(target, 1e-9) / q.level_sigma0), 1e-6);
    layer.weights_rgb.resize(n);
    layer.level_pos.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double pos = std::clamp(static_cast<double>(i) / real_last, 0.0, 1.0);
        layer.level_pos[i] = static_cast<float>(pos);
        const Rgb t = level_tint(in.tint, pos);
        layer.weights_rgb[i] = {static_cast<float>(wc[0][i] * t.r), static_cast<float>(wc[1][i] * t.g),
                                static_cast<float>(wc[2][i] * t.b)};
    }
    return layer;
}

}  // namespace

GlowPlan make_glow_plan(const GlowSettings& s, Size src, bool can_expand) {
    GlowPlan plan;
    plan.quality = quality_params(s.quality);
    const double radius = std::max(finite_or(s.radius, 0.0), 0.0);
    const bool streak_on = s.streak.enabled && radius > 0.0;
    const double streak_len = streak_on ? radius * std::clamp(finite_or(s.streak.length, 3.0), 0.0, 20.0) : 0.0;
    plan.margin = (can_expand && s.expand) ? glow_margin(std::max(radius, streak_len), src, kTailFactor) : 0;
    plan.canvas = expanded_size(src, plan.margin);
    if (radius <= 0.0 || plan.canvas.width <= 0 || plan.canvas.height <= 0) return plan;

    LayerInput main;
    main.radius = radius;
    aspect_axes(s.aspect, main.kx, main.ky);
    main.angle_deg = s.angle_deg;
    main.mode = s.mode;
    main.falloff = s.falloff;
    main.downsample = s.downsample;
    main.rgb_radius = s.rgb_radius;
    {
        const double a = std::clamp(finite_or(s.ca_radius, 0.0), 0.0, 4.0);
        main.rgb_radius[0] *= 1.0 + a;
        main.rgb_radius[2] /= 1.0 + a;
    }
    main.tint = &s.tint;
    plan.main = build_layer(main, plan.canvas, plan.quality);

    if (streak_on && streak_len > 0.0) {
        LayerInput st;
        st.radius = streak_len;
        st.kx = 1.0;
        st.ky = std::exp2(-1.0 - (kStreakThinStops - 1.0) * (1.0 - std::clamp(finite_or(s.streak.thickness, 0.35), 0.0, 1.0)));
        st.angle_deg = s.streak.angle_deg;
        st.gain = kStreakGain / std::sqrt(st.ky);  // 細い筋ほど光が長く薄まるので、太さの平方根で明るさを補う
        plan.streak = build_layer(st, plan.canvas, plan.quality);
    }
    return plan;
}

}  // namespace deepglow
