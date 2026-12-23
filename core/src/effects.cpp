#include "deepglow/effects.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace deepglow {
namespace {

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

// splitmix64 の仕上げで 0〜1 の疑似乱数 (1.4.0 と同じ: z = 種 × C1 + C2 + i × 黄金比)
constexpr std::uint64_t kSeedMul = 0xD1B54A32D192ED03ull;
constexpr std::uint64_t kSeedAdd = 0x632BE59BD9B4E019ull;
constexpr std::uint64_t kGolden = 0x9E3779B97F4A7C15ull;

double mix01(std::uint64_t z) {
    z ^= z >> 30;
    z *= 0xBF58476D1CE4E5B9ull;
    z ^= z >> 27;
    z *= 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<double>(static_cast<std::int64_t>(z >> 11)) * 0x1p-53;
}

std::uint64_t seed_base(std::int64_t seed) { return static_cast<std::uint64_t>(seed) * kSeedMul + kSeedAdd; }

// なめらかな 1 次元のノイズ (0〜1)。整数の位置ごとの乱数を smoothstep でつなぐ
double value_noise(double x, std::int64_t seed) {
    const double fl = std::floor(x);
    const auto i = static_cast<std::uint64_t>(static_cast<std::int64_t>(fl));
    const double f = x - fl;
    const double w = (3.0 - (f + f)) * (f * f);
    const std::uint64_t b = seed_base(seed);
    const double u0 = mix01(i * kGolden + b);
    const double u1 = mix01(i * kGolden + kGolden + b);
    return u0 * (1.0 - w) + u1 * w;
}

}  // namespace

double flicker_gain(FlickerType type, double strength, double speed, double seed, double t) {
    if (!std::isfinite(strength) || strength < 0.0) return 1.0;
    const double s = std::min(strength, 1.0);
    if (type == FlickerType::None || s <= 0.0) return 1.0;
    double sp = std::isfinite(speed) ? speed : 8.0;
    sp = sp < 0.01 ? 0.01 : std::min(sp, 1000.0);
    double sd = 0.0;
    if (std::isfinite(seed)) sd = seed < -1e9 ? -7e9 : (seed > 1e9 ? 7e9 : 7.0 * seed);
    const std::int64_t si = std::llround(sd);
    const double x = sp * (std::isfinite(t) ? t : 0.0);
    double v = 0.0;
    if (type == FlickerType::Smooth) {
        // 炎・ろうそく: 2 つの周期のノイズを重ねて、ゆらゆら揺れる
        const double n1 = value_noise(x, si);
        const double n2 = value_noise(2.7 * x + 13.1, si + 101);
        v = (n2 * 0.35 + n1) / 1.35;
    } else {
        // 点滅 (ネオン管): 変化 1 回のうち 25% は半周期ごとに深く暗くなり (0.7〜1)、残りはわずかに揺れる (0〜0.15)
        const double fl = std::floor(x);
        const auto k = static_cast<std::uint64_t>(static_cast<std::int64_t>(fl));
        if (mix01(seed_base(si + 7) + k * kGolden) < 0.25) {
            const std::uint64_t half = 2 * k + ((x - fl) >= 0.5 ? 1 : 0);
            v = 0.3 * mix01(half * kGolden + seed_base(si + 13)) + 0.7;
        } else {
            v = 0.15 * mix01(seed_base(si + 29) + k * kGolden);
        }
    }
    return 1.0 - s * std::clamp(v, 0.0, 1.0);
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

Reveal reveal(double amount, double threshold, double softness) {
    const double a = std::clamp(finite_or(amount, 1.0), 0.0, 1.0);
    const double th = std::clamp(finite_or(threshold, 0.0), 0.0, 1.0);
    Reveal r;
    // しきい値は 1 + しきい値の幅 へ向けて上げる (明るい所から光り始める)。光は出現の 2 乗で弱める
    const double t = 1.0 - a;
    const double top = 1.0 + std::max(finite_or(softness, 0.0), 0.0);  // しきい値の幅の分だけ上まで上げると光が消える
    r.threshold = th + (top - th) * (t * t * (3.0 - 2.0 * t));
    r.gain = a * a;
    return r;
}

std::array<ShinePass, kShinePasses> shine_passes(double length, double decay) {
    std::array<ShinePass, kShinePasses> out{};
    // 1.4.0 は長さを float で持っていた (同じ定数にするため、いったん float にする)
    const double len = std::clamp(static_cast<double>(static_cast<float>(finite_or(length, 0.5))), 0.0, 0.95);
    const double dc = std::max(finite_or(decay, 2.0), 0.0);
    // 全体の歩みの数 (taps^3) で、log の距離 -ln(1 - 長さ) と減衰を割る
    const double total = std::pow(static_cast<double>(kShineTaps), kShinePasses);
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

ShineAxis shine_axis(int canvas, int base_canvas, int div) {
    ShineAxis a;
    const int d = std::max(div, 1), base = std::max(base_canvas, 1);
    a.pitch = static_cast<double>(base) / ((base + d - 1) / d);
    const double shift = 0.5 * (canvas - base);  // 左 (上) に増えた余白
    a.origin = shift - std::ceil(shift / a.pitch - 1e-9) * a.pitch;
    a.size = std::max(static_cast<int>(std::ceil((canvas - a.origin) / a.pitch - 1e-9)), 1);
    return a;
}

}  // namespace deepglow
