#include "deepglow/glow_plan.hpp"

#include <array>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace deepglow {

QualityParams quality_params(Quality q) {
    switch (q) {
        case Quality::Low: return {0.8, 2, false, false, 1.0};
        case Quality::High: return {1.5, 4, true, true, 1.7};
        case Quality::Standard:
        default: return {1.0, 2, true, true, 1.25};
    }
}

BlurKernel blur_kernel(double sigma, int taps) {
    BlurKernel k;
    const double sg = std::max(std::isfinite(sigma) ? sigma : 1.0, 0.1);
    const int t = std::clamp(taps, 0, 4);  // 片側 4 タップ (= 組 2 つ) まで
    double w[5] = {1.0, 0.0, 0.0, 0.0, 0.0};
    double total = 1.0;
    for (int i = 1; i <= t; ++i) {
        w[i] = std::exp(-0.5 * i * i / (sg * sg));
        total += 2.0 * w[i];
    }
    for (double& v : w) v /= total;
    k.bk0[0] = static_cast<float>(w[0]);
    int pairs = 0;
    for (int pr = 0; pr < 2; ++pr) {
        const int a = 1 + 2 * pr, b = a + 1;
        const double wa = a <= t ? w[a] : 0.0, wb = b <= t ? w[b] : 0.0;
        if (wa + wb <= 0.0) break;
        const double pos = (a * wa + b * wb) / (wa + wb);
        if (pr == 0) {
            k.bk0[1] = static_cast<float>(pos);
            k.bk0[2] = static_cast<float>(wa + wb);
        } else {
            k.bk0[3] = static_cast<float>(pos);
            k.bk1[0] = static_cast<float>(wa + wb);
        }
        ++pairs;
    }
    k.bk1[1] = static_cast<float>(pairs);
    return k;
}

namespace {

// blur_kernel の重みの分散 (画素²)
double blur_variance(double sigma, int taps) {
    double sum = 1.0, var = 0.0;
    for (int i = 1; i <= taps; ++i) {
        const double w = std::exp(-0.5 * i * i / (sigma * sigma));
        sum += 2.0 * w;
        var += 2.0 * w * i * i;
    }
    return var / sum;
}

}  // namespace

BlurKernel smooth_blur_kernel(double sigma, int taps, double k) {
    const int t = std::clamp(taps, 0, 4);
    const double sg = std::max(std::isfinite(sigma) ? sigma : 1.0, 0.1);
    const double want = blur_variance(sg, t) - std::clamp(std::isfinite(k) ? k : 0.0, 0.0, 1.0) * 5.0 / 12.0;
    double lo = 0.1, hi = sg;  // 分散は σ とともに増えるので、二分法で求める
    for (int i = 0; i < 50; ++i) {
        const double mid = 0.5 * (lo + hi);
        (blur_variance(mid, t) < want ? lo : hi) = mid;
    }
    return blur_kernel(hi, t);
}

int warp_reads(const Warp& w) { return std::max(w.taps, 1) * (w.smooth > 0.0f ? 4 : 1); }

PixelRect warp_rect(PixelRect r, const Warp& w, Size canvas, Size level0) {
    if (r.empty()) return {};
    const double taps = warp_reads(w);
    const double hx = std::abs(static_cast<double>(w.step[0])) * (taps - 1.0) * 0.5 + 2.0;
    const double hy = std::abs(static_cast<double>(w.step[1])) * (taps - 1.0) * 0.5 + 2.0;
    const double cx = canvas.width * 0.5, cy = canvas.height * 0.5;
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    for (int k = 0; k < 4; ++k) {
        const double x = ((k & 1) ? r.x1 + hx : r.x0 - hx) - cx;
        const double y = ((k & 2) ? r.y1 + hy : r.y0 - hy) - cy;
        // 作業空間の画素 i の中心 i + 0.5 = A (x - キャンバス中心) + origin
        const double u[2] = {w.a[0] * x + w.a[1] * y + w.origin[0] - 0.5, w.a[2] * x + w.a[3] * y + w.origin[1] - 0.5};
        for (int j = 0; j < 2; ++j) {
            if (!std::isfinite(u[j])) return full_rect(level0);
            lo[j] = std::min(lo[j], u[j]);
            hi[j] = std::max(hi[j], u[j]);
        }
    }
    const double lim = 1e8;  // int に入る範囲で
    auto fl = [&](double v) { return static_cast<int>(std::clamp(std::floor(v), -lim, lim)); };
    auto ce = [&](double v) { return static_cast<int>(std::clamp(std::ceil(v), -lim, lim)); };
    return expand_rect(PixelRect{fl(lo[0]) - 1, fl(lo[1]) - 1, ce(hi[0]) + 2, ce(hi[1]) + 2}, 0, level0);
}

int write_guard(const BlurKernel& k) { return std::max(7, 2 * blur_reach(k)) + 2; }

int blur_reach(const BlurKernel& k) {
    const int pairs = static_cast<int>(k.bk1[1]);
    const double far = pairs >= 2 ? std::max(std::abs(k.bk0[3]), std::abs(k.bk0[1])) : (pairs >= 1 ? std::abs(k.bk0[1]) : 0.0);
    return static_cast<int>(std::ceil(far)) + 2;
}

double shine_reach(Size src, const ShineSettings& s) {
    if (!s.enabled || src.width <= 0 || src.height <= 0) return 0.0;
    const double len = std::clamp(std::isfinite(s.length) ? s.length : 0.0, 0.0, 0.95);
    if (len <= 0.0) return 0.0;
    const double cx = std::isfinite(s.cx) ? s.cx : 0.0, cy = std::isfinite(s.cy) ? s.cy : 0.0;
    double far = 0.0;
    for (int i = 0; i < 4; ++i) {
        const double x = ((i & 1) ? 0.5 : -0.5) * src.width - cx;
        const double y = ((i & 2) ? 0.5 : -0.5) * src.height - cy;
        far = std::max(far, std::hypot(x, y));
    }
    return far * len / (1.0 - len);
}

int shine_margin(Size src, const ShineSettings& s, double amount) {
    const double want = std::ceil(shine_reach(src, s) * std::max(amount, 0.0));
    return want >= kMaxTextureSize ? kMaxTextureSize : static_cast<int>(want);
}

ExpLevels exp_levels(double target, double sigma0, int by_size) {
    // level_weights (指数) と同じ決め方
    ExpLevels e;
    e.real = std::log2(std::max(target, 1e-9) / sigma0) + 1.0;
    if (e.real <= 1.0) return e;
    e.levels = static_cast<int>(std::ceil(e.real - 1e-9));
    e.fade_band = true;
    if (e.levels > by_size) {
        e.levels = by_size;
        e.fade_band = false;
    }
    return e;
}

Rgb tint_at(const TintSettings& tint, double position) {
    Rgb c{1.0, 1.0, 1.0};
    if (tint.mode == TintMode::Multiply) c = tint.color;
    else if (tint.mode == TintMode::Multicolor) c = sample_gradient(tint.gradient, position);
    else return c;
    const double k = std::clamp(std::isfinite(tint.strength) ? tint.strength : 1.0, 0.0, 1.0);
    return {1.0 + (c.r - 1.0) * k, 1.0 + (c.g - 1.0) * k, 1.0 + (c.b - 1.0) * k};
}

void aspect_axes(double aspect, double& kx, double& ky) {
    const double e = std::clamp(std::isfinite(aspect) ? aspect : 1.0, 0.0, 2.0) - 1.0;  // -1〜1
    const double k = std::exp2(-kAspectStops * std::fabs(e));
    kx = e < 0.0 ? k : 1.0;
    ky = e > 0.0 ? k : 1.0;
}

namespace {

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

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

// count_canvas = 段数の上限を決めるキャンバス (1.8.1 の余白を付けた大きさ。余白の決め方を変えても段数は同じ。1.8.2)
GlowLayer build_layer(const LayerInput& in, Size canvas, Size count_canvas, const QualityParams& q) {
    GlowLayer layer;
    if (!(in.radius > 0.0) || canvas.width <= 0 || canvas.height <= 0) return layer;
    Warp& w = layer.warp;
    const double kx = std::clamp(in.kx, 1.0 / kMaxWarpTaps, 1.0);
    const double ky = std::clamp(in.ky, 1.0 / kMaxWarpTaps, 1.0);
    const double m = std::min(kx, ky);

    // 作業空間の (揃える前の) 大きさと変換
    Size raw = canvas;
    Size count_size = count_canvas;  // 段数を決める大きさ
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
        // 段数は揃える前の大きさで決め (1.4.0 と同じ)、作業空間は偶数に揃える (キャンバス中心 = 作業空間の中心が画素の境目に来る)
        const auto up = [](double v) { return std::max(1, static_cast<int>(std::ceil(v - 1e-6))); };
        const auto rotated = [&](Size z) {
            const double hx = (std::fabs(a00) * z.width + std::fabs(a01) * z.height) * 0.5;
            const double hy = (std::fabs(a10) * z.width + std::fabs(a11) * z.height) * 0.5;
            return Size{up(2.0 * hx), up(2.0 * hy)};
        };
        count_size = rotated(count_canvas);
        const Size work = rotated(canvas);
        raw = {std::max(2, (work.width + 1) / 2 * 2), std::max(2, (work.height + 1) / 2 * 2)};
        // 作業空間の 1 画素はキャンバスで「B の列ベクトル」の範囲を覆う (短い方は必ず 1px)
        const bool x_major = sx <= sy;
        const double major = x_major ? 1.0 / sx : 1.0 / sy;
        const double dir_x = x_major ? b00 : b01, dir_y = x_major ? b10 : b11;
        w.taps = std::clamp(static_cast<int>(std::ceil(major - 1e-9)), 1, kMaxWarpTaps);
        w.step[0] = static_cast<float>(dir_x / w.taps);
        w.step[1] = static_cast<float>(dir_y / w.taps);
    }

    // 段と重み。R/G/B の半径倍率ごとに段の重みを求め、いちばん多い段数に揃える
    const int by_size = pyramid_levels(1e300, count_size, 1.0);
    const double target = in.radius * m * 0.5;  // いちばん外側の段の σ (作業空間の px)
    std::vector<double> wt = level_weights(in, target, q.level_sigma0, by_size);
    std::array<std::vector<double>, 3> wc;
    std::size_t n = wt.size();
    layer.target = target;
    layer.by_size = by_size;
    for (int c = 0; c < 3; ++c) {
        const double mult = std::clamp(finite_or(in.rgb_radius[static_cast<std::size_t>(c)], 1.0), 0.0, 8.0);
        layer.channel_target[static_cast<std::size_t>(c)] = target * mult;
        wc[static_cast<std::size_t>(c)] = level_weights(in, target * mult, q.level_sigma0, by_size);
        n = std::max(n, wc[static_cast<std::size_t>(c)].size());
    }
    const int levels = static_cast<int>(n);

    // S8: 作業空間は 2^n に揃えない。変換なしならキャンバスを偶数に揃えた大きさ (キャンバスは左上に置く。
    // 段数は揃える前の大きさで決める。1.4.0 と同じ)
    w.work = w.stretched ? raw : even_size(raw);
    w.origin[0] = static_cast<float>(w.stretched ? w.work.width / 2 : canvas.width * 0.5);
    w.origin[1] = static_cast<float>(w.stretched ? w.work.height / 2 : canvas.height * 0.5);
    layer.pyramid = make_pyramid(w.work, w.origin[0], w.origin[1], levels);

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
    for (std::size_t c = 0; c < 3; ++c)
        for (double v : wc[c]) layer.channel_light[c] += v;

    // 段ごとの色 (ティント)。段の位置は半径から求めた実数の段数で 0〜1 に (半径を動かしても色が飛ばない)
    const double real_last = std::max(std::log2(std::max(target, 1e-9) / q.level_sigma0), 1e-6);
    layer.weights_rgb.resize(n);
    layer.level_pos.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double pos = std::clamp(static_cast<double>(i) / real_last, 0.0, 1.0);
        layer.level_pos[i] = static_cast<float>(pos);
        const Rgb t = in.tint ? tint_at(*in.tint, pos) : Rgb{1.0, 1.0, 1.0};
        layer.weights_rgb[i] = {static_cast<float>(wc[0][i] * t.r), static_cast<float>(wc[1][i] * t.g),
                                static_cast<float>(wc[2][i] * t.b)};
    }
    return layer;
}

// 筋をなめらかに作る割合 (1.8.1)。target = いちばん外側の段の σ (作業空間の px)
double streak_smoothness(double target, double sigma0) {
    const double real = std::log2(std::max(target, 1e-9) / sigma0) + 1.0;
    return std::clamp((kStreakSmoothEnd - real) / (kStreakSmoothEnd - kStreakSmoothFull), 0.0, 1.0);
}

// なめらかに作る筋が、余白で縦にまっすぐ切れて見えない長さ (キャンバスの px。1.8.1)。
// 半径が小さいと、筋の広がりは半径ではなく作業空間の画素の大きさで決まるので、半径 × kTailFactor では足りない。
// 広い光の縁から x σ 離れた所の明るさ ≒ 0.12 × 段の重み × exp(-x²/2) が kStreakCutLight になる所まで (読む範囲の 6 画素を上限に)
double streak_reach(const LayerInput& in, double strength, const QualityParams& q) {
    const double px = 1.0 / in.ky;  // 作業空間の 1 画素 = キャンバスの何 px か
    const double sigma = std::sqrt(blur_variance(q.blur_sigma, q.taps) + 0.25);  // 段 0 の広がり (作業空間の px)
    const std::vector<double> w = level_weights(in, in.radius * in.ky * 0.5, q.level_sigma0, kMaxLevels);
    double reach = 0.0;
    for (std::size_t i = 0; i < w.size(); ++i) {
        const double ratio = 0.12 * w[i] * strength / kStreakCutLight;
        if (!(ratio > 1.0)) continue;
        reach = std::max(reach, std::ldexp(px, static_cast<int>(i)) * std::min(sigma * std::sqrt(2.0 * std::log(ratio)), 6.0));
    }
    return reach;
}

// 筋の設定 → 層の入力と、なめらかに作る割合 (1.8.1)。長さ 0 なら筋は無し
struct StreakInput {
    LayerInput in;
    double smooth = 0.0;
};
StreakInput streak_input(const GlowSettings& s, double radius, const QualityParams& q) {
    StreakInput st;
    const bool on = s.streak.enabled && radius > 0.0;
    st.in.radius = on ? radius * std::clamp(finite_or(s.streak.length, 3.0), 0.0, 20.0) : 0.0;
    st.in.kx = 1.0;
    st.in.ky = std::exp2(-1.0 - (kStreakThinStops - 1.0) * (1.0 - std::clamp(finite_or(s.streak.thickness, 0.35), 0.0, 1.0)));
    st.in.angle_deg = s.streak.angle_deg;
    st.in.gain = kStreakGain / std::sqrt(st.in.ky);  // 細い筋ほど光が長く薄まるので、太さの平方根で明るさを補う
    // 段が少ない筋 (半径が小さい・とても細い) は、縁が作業空間の画素の形の階段に見えるので、なめらかに作る (1.8.1)
    if (st.in.radius > 0.0) st.smooth = streak_smoothness(st.in.radius * st.in.ky * 0.5, q.level_sigma0);
    return st;
}

double ray_length(const GlowSettings& s, double radius) {
    return s.rays.enabled && radius > 0.0 ? radius * std::clamp(finite_or(s.rays.length, 4.0), 0.0, 20.0) : 0.0;
}

// 1.8.1 までの余白 (上下左右同じ): 半径・長さ × 2 × 広げる量
int uniform_margin(const GlowSettings& s, Size src, double radius, const StreakInput& st, const QualityParams& q, double amount) {
    // 絞り (1.5.0): 形によっては光が 半径 × kTailFactor より遠くまで届くので、その分を足す (他の種類は今までどおり)
    const double glow_r = s.mode == GlowMode::Iris ? radius * std::max(1.0, iris_reach(s.iris) / kTailFactor) : radius;
    double streak_r = st.in.radius;
    if (st.smooth > 0.0) {
        // 強さを動かしたとき 1px ずつ大きさが変わって毎フレーム作り直しにならないよう、16px 刻みに切り上げる
        const double want = std::ceil(streak_reach(st.in, std::clamp(finite_or(s.streak.gain, 1.0), 0.0, 1e9), q) / 16.0) * 16.0;
        streak_r += st.smooth * std::max(want / kTailFactor - st.in.radius, 0.0);
    }
    const int glow = glow_margin(std::max({glow_r, streak_r, ray_length(s, radius)}), src, kTailFactor * amount);
    const int shine = shine_margin(src, s.shine, amount);  // 広げる量を掛けてから切り上げる (1.4.0 と同じ)
    return clamp_margin(std::max(glow, shine), src);
}

// 余白を決めたあとの計画。base = 1.8.1 の余白
GlowPlan build_plan(const GlowSettings& s, Size src, Margin margin, int base, const StreakInput& st) {
    GlowPlan plan;
    plan.quality = quality_params(s.quality);
    plan.kernel = blur_kernel(plan.quality.blur_sigma, plan.quality.taps);
    plan.margin = margin;
    plan.canvas = expanded_size(src, margin);
    plan.base_margin = base;
    plan.base_canvas = expanded_size(src, base);
    if (plan.canvas.width <= 0 || plan.canvas.height <= 0) return plan;
    const double radius = std::max(finite_or(s.radius, 0.0), 0.0);
    if (radius <= 0.0) return plan;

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
    plan.main = build_layer(main, plan.canvas, plan.base_canvas, plan.quality);
    if (s.mode == GlowMode::Iris && !plan.main.empty()) {
        plan.iris = make_iris_plan(plan.main, s, plan.quality);
        plan.iris_detail = s.iris.detail;
    }

    if (st.in.radius > 0.0) {
        plan.streak = build_layer(st.in, plan.canvas, plan.base_canvas, plan.quality);
        if (st.smooth > 0.0) {
            plan.streak.warp.smooth = static_cast<float>(st.smooth);
            plan.streak.kernel_x = smooth_blur_kernel(plan.quality.blur_sigma, plan.quality.taps, st.smooth);
        }
    }

    if (const double ray_len = ray_length(s, radius); ray_len > 0.0) {
        const int lines = std::clamp(s.rays.count / 2, 1, kMaxRayLines);
        const double short_ratio = std::clamp(finite_or(s.rays.short_ratio, 1.0), 0.0, 1.0);
        LayerInput rl;
        rl.kx = 1.0;
        // 光条の太さ: 0 → 1:32、0.5 → 1:16、1 → 1:8 (筋より太めで、変化も穏やか)
        rl.ky = std::exp2(-kRayThinMin - kRayThinStops * (1.0 - std::clamp(finite_or(s.rays.thickness, 0.5), 0.0, 1.0)));
        rl.falloff = std::clamp(finite_or(s.rays.falloff, 2.75), 0.5, 4.0);
        rl.gain = kRayGain / std::sqrt(rl.ky);
        for (int i = 0; i < lines; ++i) {
            const bool is_short = (i % 2) == 1 && lines >= 2;
            if (is_short && short_ratio <= 0.0) continue;  // 0 なら 1 本おきの線を作らない
            rl.radius = ray_len * (is_short ? short_ratio : 1.0);
            rl.angle_deg = finite_or(s.rays.angle_deg, 0.0) + 180.0 * i / lines;
            GlowLayer layer = build_layer(rl, plan.canvas, plan.base_canvas, plan.quality);
            if (!layer.empty()) plan.rays.push_back(std::move(layer));
        }
    }
    // 丸いグローの段 0 を合成で作る (S14): 丸いグローだけのとき (筋・光条・「グローの入力」の表示がない) に限る
    plan.main_only = plan.streak.empty() && plan.rays.empty() && !s.view_input;
    // 絞りの FFT を段 0 でするときは、段 0 を合成で作れない (段 0 の光は FFT の結果)
    plan.fuse_level0 = plan.main_only && !plan.main.empty() && !plan.main.warp.stretched && plan.main.start_level == 0 &&
                       plan.main.levels() >= kFuseMinLevels && !(plan.iris.enabled && plan.iris.level == 0);
    return plan;
}

}  // namespace

GlowPlan make_glow_plan(const GlowSettings& s, Size src, bool can_expand) {
    const QualityParams q = quality_params(s.quality);
    const double radius = std::max(finite_or(s.radius, 0.0), 0.0);
    const StreakInput st = streak_input(s, radius, q);
    if (!can_expand || !s.expand) return build_plan(s, src, {}, 0, st);
    const double amount = std::clamp(finite_or(s.expand_amount, 1.0), 0.0, 1.0);
    const int base = uniform_margin(s, src, radius, st, q, amount);
    GlowPlan plan = build_plan(s, src, {base, base}, base, st);
    // 光が切れて見えないように広げ、届かない向きは狭める (1.8.2)
    Margin m = fit_margin(plan, s, src, amount < 1.0 ? uniform_margin(s, src, radius, st, q, 1.0) : base, amount);
    while (!(m == plan.margin)) {
        GlowPlan fitted = build_plan(s, src, m, base, st);
        if (!plan.iris.enabled || (fitted.iris.enabled && fitted.iris.level <= plan.iris.level)) return fitted;
        // 絞りの形を作る FFT の大きさには上限があり、広くすると形が粗くなる (または作れなくなる)。粗くならない所まで、広げる分を減らす
        const auto less = [&](int v) { return v > base ? base + (v - base) / (2 * kMarginStep) * kMarginStep : v; };
        const Margin next{less(m.x), less(m.y)};
        if (next == m) break;
        m = next;
    }
    return plan;
}

void clear_light(GlowPlan& plan) {
    plan.main = {};
    plan.streak = {};
    plan.rays.clear();
    plan.iris = {};
    plan.main_only = plan.fuse_level0 = false;
}

}  // namespace deepglow
