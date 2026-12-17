#include "deepglow/effects.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace deepglow {
namespace {

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

// 整数 2 つから 0〜1 の疑似乱数
double hash01(std::int64_t a, std::int64_t b) {
    std::uint64_t x = static_cast<std::uint64_t>(a) * 0x9E3779B97F4A7C15ull ^ (static_cast<std::uint64_t>(b) + 0x632BE59BD9B4E019ull);
    x ^= x >> 31;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 33;
    return static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
}

// なめらかな 1 次元のノイズ (0〜1)
double value_noise(double x, std::int64_t seed) {
    const double i = std::floor(x);
    const double f = x - i;
    const double u = f * f * (3.0 - 2.0 * f);
    const auto k = static_cast<std::int64_t>(i);
    return hash01(k, seed) * (1.0 - u) + hash01(k + 1, seed) * u;
}

}  // namespace

double flicker_gain(FlickerType type, double strength, double speed, double seed, double t) {
    const double s = std::clamp(finite_or(strength, 0.0), 0.0, 1.0);
    if (type == FlickerType::None || s <= 0.0) return 1.0;
    const double x = finite_or(t, 0.0) * std::clamp(finite_or(speed, 8.0), 0.0, 1000.0);
    const auto sd = static_cast<std::int64_t>(std::llround(finite_or(seed, 0.0) * 7919.0));
    if (type == FlickerType::Smooth) {
        // 炎・ろうそく: 2 つの周期のノイズを重ねて、ゆらゆら揺れる
        const double n = 0.65 * value_noise(x, sd) + 0.35 * value_noise(x * 2.7 + 13.1, sd + 101);
        return 1.0 - s * n;
    }
    // 点滅 (ネオン管): ふだんはわずかに揺れ、ときどき (変化 1 回のうち約 15%) 急に暗くなる
    const double i = std::floor(x);
    const auto k = static_cast<std::int64_t>(i);
    const double jitter = 0.1 * value_noise(x * 3.0, sd + 7);
    if (hash01(k, sd + 31) < 0.15) {
        const double depth = 0.6 + 0.4 * hash01(k, sd + 57);
        return 1.0 - s * std::max(depth, jitter);
    }
    return 1.0 - s * jitter;
}

double position_mask_value(const PositionMask& m, double x, double y) {
    if (m.shape == MaskShape::None) return 1.0;
    const double th = finite_or(m.angle_deg, 0.0) * std::numbers::pi / 180.0;
    const double c = std::cos(th), sn = std::sin(th);
    const double dx = x + 0.5 - m.cx, dy = y + 0.5 - m.cy;
    const double lx = c * dx + sn * dy, ly = -sn * dx + c * dy;
    const double hx = std::max(m.half_w, 0.5), hy = std::max(m.half_h, 0.5);
    double sdf = 0.0;
    if (m.shape == MaskShape::Linear) {
        sdf = lx;
    } else if (m.shape == MaskShape::Circle) {
        sdf = (std::hypot(lx / hx, ly / hy) - 1.0) * std::min(hx, hy);
    } else {
        const double qx = std::fabs(lx) - hx, qy = std::fabs(ly) - hy;
        sdf = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0);
    }
    const double t = std::clamp(0.5 - sdf / std::max(m.blur, 0.5), 0.0, 1.0);
    double v = t * t * (3.0 - 2.0 * t);
    if (m.invert) v = 1.0 - v;
    return 1.0 - std::clamp(m.strength, 0.0, 1.0) * (1.0 - v);
}

Reveal reveal(double amount, double threshold) {
    const double a = std::clamp(finite_or(amount, 1.0), 0.0, 1.0);
    const double th = std::clamp(finite_or(threshold, 0.0), 0.0, 1.0);
    Reveal r;
    // しきい値は 1 へ向けて上げる (明るい所から光り始める)。光は緩急を付けて弱める
    const double t = 1.0 - a;
    r.threshold = th + (1.0 - th) * t * (2.0 - t);
    r.gain = a * a * (3.0 - 2.0 * a);
    return r;
}

std::array<ShinePass, kShinePasses> shine_passes(double length, double decay) {
    std::array<ShinePass, kShinePasses> out{};
    const double len = std::clamp(finite_or(length, 0.5), 0.0, 0.95);
    const double dc = std::max(finite_or(decay, 2.0), 0.0);
    // 全体の歩みの数 (taps^3 - 1) で、log の距離 -ln(1 - 長さ) と減衰を割る
    const double total = std::pow(static_cast<double>(kShineTaps), kShinePasses) - 1.0;
    const double step = -std::log(1.0 - len) / total;
    const double dec = dc / total;
    double k = 1.0;
    for (auto& p : out) {
        p.step = static_cast<float>(step * k);
        p.decay = static_cast<float>(dec * k);
        k *= kShineTaps;
    }
    return out;
}

}  // namespace deepglow
