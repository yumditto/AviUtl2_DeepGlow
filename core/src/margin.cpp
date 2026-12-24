// オブジェクトの余白 (1.8.2)。考え方は glow_plan.hpp の「余白」
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include "deepglow/glow_plan.hpp"

namespace deepglow {

namespace {

double finite_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

// 段 i の光は、縮小・ぼかし・拡大をすべて通ると、その段の画素で σ = sigma のぼけになり、end 画素より外では元の 100 万分の 1 以下
// になる。どちらも、シェーダと同じ計算に明るい面の縁を通して測った値 (level_sigma0 は半径と段の対応を決める値で、実際の広がりはこれより広い)
struct LevelSpread {
    double sigma, end;
};
LevelSpread level_spread(Quality q) {
    switch (q) {
        case Quality::Low: return {1.17, 5.0};
        case Quality::High: return {1.94, 8.0};
        case Quality::Standard:
        default: return {1.58, 6.5};
    }
}

// 平均 0・幅 1 のガウスの、t より外側の割合
double tail(double t) { return 0.5 * std::erfc(t / std::numbers::sqrt2); }

// 光の層 1 つの、余白の軸の向きの広がり
struct Reach {
    const GlowLayer* layer = nullptr;
    double gain = 0.0;     // 段の重みに掛ける強さ
    double px[2] = {1, 1}; // 作業空間の 1 画素の、キャンバスの (x, y) 方向の広がり (px)
    int levels = 0;        // 見積もる段の数 (絞りの形にする段は別に数える)
    const std::vector<std::array<float, 3>>* weights = nullptr;  // 段の重み
};

std::vector<Reach> reaches(const GlowPlan& p, const GlowSettings& s, double dirt) {
    std::vector<Reach> out;
    auto add = [&](const GlowLayer& l, double gain, int levels) {
        if (l.empty()) return;
        Reach r;
        r.layer = &l;
        r.gain = std::clamp(finite_or(gain, 1.0), 0.0, 1e9);
        // キャンバスのずれ = B × 作業空間のずれ。作業空間の丸いぼけは、行の長さだけ x / y へ広がる
        r.px[0] = std::hypot(static_cast<double>(l.warp.b[0]), static_cast<double>(l.warp.b[1]));
        r.px[1] = std::hypot(static_cast<double>(l.warp.b[2]), static_cast<double>(l.warp.b[3]));
        r.levels = std::min(levels, l.levels());
        r.weights = &l.weights_rgb;
        out.push_back(r);
    };
    const double extra = 1.0 + dirt * std::max(finite_or(s.hints.dirt, 0.0), 0.0);
    add(p.main, finite_or(s.hints.gain, 1.0) * extra, p.iris.enabled ? p.iris.level : kMaxLevels);
    // 絞りの重なりの数を決めたときは、内側の段の重みが違う (1.10.0)
    if (p.iris.enabled && !p.iris.inner.empty() && !out.empty()) out.back().weights = &p.iris.inner;
    add(p.streak, s.streak.gain, kMaxLevels);
    for (const auto& r : p.rays) add(r, s.rays.gain, kMaxLevels);
    return out;
}

double length_of(Size s, int axis) { return axis == 0 ? s.width : s.height; }

// 色収差 (ずらし) を戻す: 余白の位置 x (元画像の縁から) に見える光が、ずらす前にどこにあったか。pos = 段の位置
double unshift(const MarginHints& h, Size src, int axis, double x, double pos) {
    const double k = 1.0 - std::min(std::fabs(finite_or(h.shift_radial, 0.0)) * pos, 0.9);
    const double half = 0.5 * length_of(src, axis);
    return (half + x) * k - half - std::fabs(finite_or(axis == 0 ? h.shift_x : h.shift_y, 0.0)) * pos;
}

double source_out(const GlowSettings& s) { return std::clamp(finite_or(s.hints.source_out, 0.0), 0.0, 1e4); }

double light_of(const std::vector<Reach>& layers, const GlowSettings& s, Size src, int axis, double x) {
    const LevelSpread spread = level_spread(s.quality);
    const double out = source_out(s), len = length_of(src, axis) + 2.0 * out, other = length_of(src, 1 - axis) + 2.0 * out;
    double sum = 0.0;
    for (const Reach& r : layers) {
        for (int i = 0; i < r.levels; ++i) {
            const auto ui = static_cast<std::size_t>(i);
            const auto& w = (*r.weights)[ui];
            const double light = std::max({w[0], w[1], w[2]}) * r.gain;
            if (!(light > 0.0)) continue;
            const double sg = spread.sigma * std::ldexp(r.px[axis], i);
            const double d = unshift(s.hints, src, axis, x, r.layer->level_pos[ui]) - out;
            double l = tail(d / sg) - tail((d + len) / sg);
            // 縦横比なしの丸い光は、もう 1 つの軸の幅が狭いほど弱い (伸びた光は上限のまま)
            if (!r.layer->warp.stretched) l *= 1.0 - 2.0 * tail(0.5 * other / (spread.sigma * std::ldexp(r.px[1 - axis], i)));
            sum += light * l;
        }
    }
    return sum;
}

// なだらかに消える光 (丸いグロー・筋・光条) が届く距離 (px)
double soft_reach(const std::vector<Reach>& layers, const GlowSettings& s, Size src, int axis) {
    const double end = level_spread(s.quality).end, half = 0.5 * length_of(src, axis);
    double reach = 0.0;
    for (const Reach& r : layers) {
        for (int i = 0; i < r.levels; ++i) {
            const auto& w = (*r.weights)[static_cast<std::size_t>(i)];
            if (!(std::max({w[0], w[1], w[2]}) > 0.0f)) continue;
            // unshift の逆: ずらした後に届く所
            const double pos = r.layer->level_pos[static_cast<std::size_t>(i)];
            const double k = 1.0 - std::min(std::fabs(finite_or(s.hints.shift_radial, 0.0)) * pos, 0.9);
            const double shift = std::fabs(finite_or(axis == 0 ? s.hints.shift_x : s.hints.shift_y, 0.0)) * pos;
            reach = std::max(reach, (half + end * std::ldexp(r.px[axis], i) + source_out(s) + shift) / k - half);
        }
    }
    return reach;
}

// 絞りの形の光 (はっきり終わる) が届く距離 (px)
double iris_end(const GlowPlan& p, const GlowSettings& s, Size src, int axis) {
    if (p.iris.bands.empty() && p.iris.steps.empty()) return 0.0;  // 絞りの形の光が無い
    // 核の届く範囲 + 段 j へ縮める・段 j から拡大するときのにじみ。色収差は、いちばん外側の段の位置 1 でずれるとみなす
    const double half = 0.5 * length_of(src, axis) + source_out(s);
    const float* b = p.main.warp.b;
    const double px = axis == 0 ? std::hypot(static_cast<double>(b[0]), static_cast<double>(b[1]))
                                : std::hypot(static_cast<double>(b[2]), static_cast<double>(b[3]));
    const double r = std::ldexp((p.iris.extent + 4.0) * px, p.iris.level);
    const double shift = std::fabs(finite_or(axis == 0 ? s.hints.shift_x : s.hints.shift_y, 0.0));
    const double k = 1.0 - std::min(std::fabs(finite_or(s.hints.shift_radial, 0.0)), 0.9);
    return (half + r + shift) / k - half;
}

// 光芒が届く距離 (px)。中心から距離 d の光は d / (1 - 長さ) まで伸びる。full = 1.8.1 の余白
double shine_end(const GlowSettings& s, Size src, int axis, double full) {
    const double len = s.shine.enabled ? std::clamp(finite_or(s.shine.length, 0.0), 0.0, 0.95) : 0.0;
    if (!(len > 0.0)) return 0.0;
    const double out = source_out(s), c = std::fabs(finite_or(axis == 0 ? s.shine.cx : s.shine.cy, 0.0));
    const double end = (0.5 * length_of(src, axis) + out + c) * len / (1.0 - len) + out;
    // 縮めた画像で計算するにじみ。光芒そのものが 1.8.1 の余白に収まるなら、にじみのためには広げない
    const double blur = 16.0;
    return end <= full ? std::min(end + blur, full) : end + blur;
}

}  // namespace

double light_outside(const GlowPlan& plan, const GlowSettings& s, Size src, int axis, double x, double dirt) {
    return light_of(reaches(plan, s, dirt), s, src, axis, x);
}

double same_code_light(const ColorSpace& cs, double light) {
    return cs.transfer == 0 ? light : std::min(light, cs_decode(cs, cs_encode(ColorSpace{}, light)));
}

double overlay_boost(const ColorSpace& cs, const Rgb& tint, double strength) {
    // 暗い光 (入力の値の色で 0.5 未満) は 2 × 光 × 色
    const Rgb t = cs_from_work(cs, tint);
    const double c = cs_encode(cs, std::max({t.r, t.g, t.b}));
    const double k = cs_decode(cs, 2.0 * cs_encode(cs, kCutLight) * c) / kCutLight;
    return 1.0 + std::clamp(finite_or(strength, 1.0), 0.0, 1.0) * std::max(finite_or(k, 1.0) - 1.0, 0.0);
}

double colorize_boost(const ColorSpace& cs, const Rgb& tint, double strength) {
    // 明るさ (輝度) を変えずに色を付けるので、青のような輝度の低い色ほど成分の値が大きくなる
    const double y = cs.luma_w[0] * tint.r + cs.luma_w[1] * tint.g + cs.luma_w[2] * tint.b;
    const double k = std::max({tint.r, tint.g, tint.b}) / std::max(y, 1e-5);
    return 1.0 + std::clamp(finite_or(strength, 1.0), 0.0, 1.0) * std::max(finite_or(k, 1.0) - 1.0, 0.0);
}

double softlight_value(double m, double c) {
    if (c <= 0.5) return m - (1.0 - 2.0 * c) * m * (1.0 - m);
    const double d = m <= 0.25 ? ((16.0 * m - 12.0) * m + 4.0) * m : std::sqrt(m);
    return m + (2.0 * c - 1.0) * (d - m);
}

double softlight_boost(const ColorSpace& cs, const Rgb& tint, double strength) {
    // 暗い光は、明るい色で最大 4 倍の値になる
    const Rgb t = cs_from_work(cs, tint);
    const double c = std::clamp(cs_encode(cs, std::max({t.r, t.g, t.b})), 0.0, 1.0);
    const double k = cs_decode(cs, softlight_value(std::min(cs_encode(cs, kCutLight), 1.0), c)) / kCutLight;
    return 1.0 + std::clamp(finite_or(strength, 1.0), 0.0, 1.0) * std::max(finite_or(k, 1.0) - 1.0, 0.0);
}

double dirt_boost(double strength, double exposure, double gamma, double cut) {
    const double s = std::max(finite_or(strength, 0.0), 0.0), e = std::exp2(std::clamp(finite_or(exposure, 0.0), -20.0, 20.0));
    const double g = std::clamp(finite_or(gamma, 1.0), 0.05, 20.0);
    if (g == 1.0 || !(s > 0.0) || !(cut > 0.0)) return s * e;
    // L + 0.5 s (L e)^(1/g) = cut を解く (左辺は L について増えるだけ)。桁が大きく違うことがあるので、指数で二分する
    double lo = -300.0, hi = 0.0;  // L = cut × 2^x
    for (int i = 0; i < 80; ++i) {
        const double x = 0.5 * (lo + hi), l = cut * std::exp2(x);
        (l + 0.5 * s * std::pow(l * e, 1.0 / g) > cut ? hi : lo) = x;
    }
    return 2.0 * (std::exp2(-lo) - 1.0);
}

Margin fit_margin(const GlowPlan& base, const GlowSettings& s, Size src, int full, double amount) {
    const int b = base.base_margin;
    const Margin same{b, b};
    if (src.width <= 0 || src.height <= 0 || !(amount > 0.0) || s.hints.source_anywhere) return same;
    const double cut = s.hints.cut > 0.0 ? s.hints.cut : kCutLight;
    const std::vector<Reach> layers = reaches(base, s, 0.5);  // レンズダートは、汚れの平均くらいの明るさで数える

    int m[2] = {b, b};
    for (int axis = 0; axis < 2; ++axis) {
        const int room = std::max((kMaxTextureSize - static_cast<int>(length_of(src, axis))) / 2, 0);
        const auto px = [&](double v) { return static_cast<int>(std::min(std::ceil(v), static_cast<double>(room))); };
        const int hard = px(std::max(iris_end(base, s, src, axis), shine_end(s, src, axis, full)));
        int want = 0;
        if (light_of(layers, s, src, axis, full) > cut) {
            // 1.8.1 の余白では切れて見える: 見えなくなる所まで広げる (lo では見え、hi では見えない)
            int lo = full, hi = std::max(room, full + 1);
            while (hi - lo > 1) {
                const int mid = lo + (hi - lo) / 2;
                (light_of(layers, s, src, axis, mid) > cut ? lo : hi) = mid;
            }
            want = std::max(hi, hard);
        } else {
            // 光が届かない所には付けない
            want = std::max(hard, std::min(full, px(soft_reach(layers, s, src, axis))));
        }
        // 広げる量: 1.8.1 より広くする分にも掛ける。狭くするときは、1.8.1 の余白 (広げる量を掛けたもの) より広くしない
        const double target = want > full ? b + (want - full) * amount : std::min(want, b);
        // 1.8.1 の余白との差は kMarginStep の倍数にする
        const double steps = std::ceil((target - b) / kMarginStep - 1e-9);
        m[axis] = b + static_cast<int>(steps) * kMarginStep;
        while (m[axis] > room && m[axis] > b) m[axis] -= kMarginStep;
    }
    // 広くした分で GPU のメモリがあふれないように、面積に上限を付ける (1.8.1 より狭くはしない)
    const auto area = [&](int x, int y) { return (src.width + 2.0 * x) * (src.height + 2.0 * y); };
    const double limit = std::max(area(b, b), kMaxGrownArea);
    while (area(m[0], m[1]) > limit) {
        int& wider = m[0] >= m[1] ? m[0] : m[1];
        if (wider <= b) break;
        wider -= kMarginStep;
    }
    return {std::max(m[0], 0), std::max(m[1], 0)};
}

}  // namespace deepglow
