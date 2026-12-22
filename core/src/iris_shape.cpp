// 絞りの形を画像から作る (1.8.0)。説明は iris_shape.hpp
#include "deepglow/iris_shape.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace deepglow {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kFaint = 0.02f;  // これ以下の濃さは形に入れない (画像の汚れで大きさが変わらないように)

struct Rect {
    int x0, y0, x1, y1;
    int width() const { return x1 - x0; }
    int height() const { return y1 - y0; }
};

struct Cells {
    int width = 0, height = 0;
    std::vector<std::array<float, 4>> rgba;
};

// 範囲を、長い辺が kIrisMaskSize 以下になる整数の倍率でまとめて読む (大きい画像は間を飛ばして平均する)
Cells reduce(const Rect& r, int image_width, const std::function<void(int, float*)>& read_row) {
    const int f = std::max(1, (std::max(r.width(), r.height()) + kIrisMaskSize - 1) / kIrisMaskSize);
    const int step = std::max(1, f / 2);
    Cells c;
    c.width = (r.width() + f - 1) / f;
    c.height = (r.height() + f - 1) / f;
    c.rgba.assign(static_cast<std::size_t>(c.width) * static_cast<std::size_t>(c.height), {0, 0, 0, 0});
    std::vector<int> count(c.rgba.size(), 0);
    std::vector<float> row(static_cast<std::size_t>(image_width) * 4);
    for (int y = r.y0; y < r.y1; y += step) {
        read_row(y, row.data());
        const auto cy = static_cast<std::size_t>((y - r.y0) / f) * static_cast<std::size_t>(c.width);
        for (int x = r.x0; x < r.x1; x += step) {
            const std::size_t i = cy + static_cast<std::size_t>((x - r.x0) / f);
            const float* p = &row[static_cast<std::size_t>(x) * 4];
            for (std::size_t k = 0; k < 4; ++k) c.rgba[i][k] += std::isfinite(p[k]) ? std::clamp(p[k], 0.0f, 1.0f) : 0.0f;
            ++count[i];
        }
    }
    for (std::size_t i = 0; i < c.rgba.size(); ++i)
        for (auto& v : c.rgba[i]) v /= static_cast<float>(std::max(count[i], 1));
    return c;
}

// 画素の色 → 形の濃さ。決め方は画像全体で 1 回だけ決める
struct Rule {
    bool alpha = false;
    std::array<float, 3> back{};
    float peak = 0.0f;
    float raw(const std::array<float, 4>& p) const {
        if (alpha) return p[3];
        float d = 0.0f;
        for (std::size_t k = 0; k < 3; ++k) d = std::max(d, std::fabs(p[k] - back[k]));
        return d;
    }
    float at(const std::array<float, 4>& p) const {
        const float v = raw(p) / peak;
        // 透けていない画像は、背景のわずかなむら (JPEG の汚れなど) を切る
        const float s = alpha ? v : (v - 0.1f) / 0.8f;
        return s <= kFaint ? 0.0f : std::min(s, 1.0f);
    }
};

bool find_rule(const Cells& c, Rule& rule) {
    float lowest = 1.0f;
    for (const auto& p : c.rgba) lowest = std::min(lowest, p[3]);
    rule.alpha = lowest < 0.5f;
    if (!rule.alpha) {
        std::array<std::vector<float>, 3> frame;
        for (int y = 0; y < c.height; ++y)
            for (int x = 0; x < c.width; ++x) {
                if (x != 0 && y != 0 && x != c.width - 1 && y != c.height - 1) continue;
                const auto& p = c.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(c.width) + static_cast<std::size_t>(x)];
                for (std::size_t k = 0; k < 3; ++k) frame[k].push_back(p[k]);
            }
        for (std::size_t k = 0; k < 3; ++k) {
            const auto mid = frame[k].begin() + static_cast<std::ptrdiff_t>(frame[k].size() / 2);
            std::nth_element(frame[k].begin(), mid, frame[k].end());
            rule.back[k] = *mid;
        }
    }
    rule.peak = 0.0f;
    for (const auto& p : c.rgba) rule.peak = std::max(rule.peak, rule.raw(p));
    return rule.peak >= (rule.alpha ? kFaint : 0.1f);
}

double lerp(double a, double b, double t) { return a + (b - a) * t; }

std::uint16_t unorm16(double v) { return static_cast<std::uint16_t>(std::lround(std::clamp(v, 0.0, 1.0) * 65535.0)); }

}  // namespace

IrisMask iris_mask_from_image(int width, int height, const std::function<void(int y, float* rgba)>& read_row) {
    IrisMask m;
    if (width <= 0 || height <= 0) return m;
    Rect area{0, 0, width, height};
    Rule rule;
    for (int pass = 0; pass < 2; ++pass) {
        const Cells c = reduce(area, width, read_row);
        if (pass == 0 && !find_rule(c, rule)) return m;
        const int f = std::max(1, (std::max(area.width(), area.height()) + kIrisMaskSize - 1) / kIrisMaskSize);
        Rect box{c.width, c.height, 0, 0};
        m.width = c.width;
        m.height = c.height;
        m.value.resize(c.rgba.size());
        for (int y = 0; y < c.height; ++y)
            for (int x = 0; x < c.width; ++x) {
                const std::size_t i = static_cast<std::size_t>(y) * static_cast<std::size_t>(c.width) + static_cast<std::size_t>(x);
                m.value[i] = rule.at(c.rgba[i]);
                if (m.value[i] > 0.0f) box = {std::min(box.x0, x), std::min(box.y0, y), std::max(box.x1, x + 1), std::max(box.y1, y + 1)};
            }
        if (box.x1 <= box.x0) return IrisMask{};
        // 大きい画像の中の小さい形は、その周りだけをもう 1 度細かく読む
        if (pass == 1 || f == 1 || 4 * std::max(box.width(), box.height()) > 3 * std::max(c.width, c.height)) break;
        const Rect a = area;
        area = {std::max(a.x0, a.x0 + (box.x0 - 1) * f), std::max(a.y0, a.y0 + (box.y0 - 1) * f),
                std::min(a.x1, a.x0 + (box.x1 + 1) * f), std::min(a.y1, a.y0 + (box.y1 + 1) * f)};
    }
    return m;
}

IrisPolar iris_polar(const IrisMask& mask) {
    IrisPolar p;
    if (mask.empty()) return p;
    const int w = mask.width, h = mask.height;
    auto cell = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return 0.0;
        return static_cast<double>(mask.value[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)]);
    };
    double sum = 0.0, cx = 0.0, cy = 0.0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double v = cell(x, y);
            sum += v;
            cx += v * (x + 0.5);
            cy += v * (y + 0.5);
        }
    if (!(sum > 0.0)) return p;
    cx /= sum;
    cy /= sum;
    double far = 0.0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (cell(x, y) > 0.0) far = std::max(far, std::hypot(x + 0.5 - cx, y + 0.5 - cy));
    far += 1.0;  // 線形補間でにじむ分
    const double unit = std::sqrt(sum / kPi);  // 同じ面積の円の半径 (画素)

    p.steps = 2 * kIrisShapeRadii;
    p.span = far / unit;
    p.value.resize(static_cast<std::size_t>(kIrisShapeAngles) * static_cast<std::size_t>(p.steps));
    p.outer.assign(static_cast<std::size_t>(kIrisShapeAngles), 0.0f);
    p.tip.assign(static_cast<std::size_t>(kIrisShapeAngles), 0.0f);
    for (int a = 0; a < kIrisShapeAngles; ++a) {
        const double th = 2.0 * kPi * a / kIrisShapeAngles;
        const double dx = std::cos(th), dy = std::sin(th);
        float* line = &p.value[static_cast<std::size_t>(a) * static_cast<std::size_t>(p.steps)];
        for (int k = 0; k < p.steps; ++k) {
            const double t = (k + 0.5) / p.steps * far;
            const double x = cx + dx * t - 0.5, y = cy + dy * t - 0.5;
            const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
            const double fx = x - ix, fy = y - iy;
            line[k] = static_cast<float>(lerp(lerp(cell(ix, iy), cell(ix + 1, iy), fx), lerp(cell(ix, iy + 1), cell(ix + 1, iy + 1), fx), fy));
        }
        for (int k = p.steps - 1; k >= 0; --k) {
            if (line[k] <= 0.0f) continue;
            p.tip[static_cast<std::size_t>(a)] = static_cast<float>(std::min((k + 1.5) / p.steps, 1.0) * p.span);
            break;
        }
        for (int k = p.steps - 1; k >= 0; --k) {
            if (line[k] < 0.5f) continue;
            const double next = k + 1 < p.steps ? line[k + 1] : 0.0;  // 濃さ 0.5 を横切る所
            const double at = k + 0.5 + (line[k] - 0.5) / std::max(line[k] - next, 1e-6);
            p.outer[static_cast<std::size_t>(a)] = static_cast<float>(std::min(at / p.steps, 1.0) * p.span);
            break;
        }
    }
    return p;
}

IrisShape make_iris_shape(const IrisPolar& p, double roundness) {
    IrisShape s;
    if (p.empty()) return s;
    const double t = std::isfinite(roundness) ? std::clamp(roundness, 0.0, 1.0) : 0.0;
    const int n = p.steps;

    // 角度ごとの伸び縮み (元の距離 = 新しい距離 × back)。縁までの距離を円 (1) に近づける
    std::array<double, kIrisShapeAngles> edge{}, back{};
    double far = 0.0;
    for (int a = 0; a < kIrisShapeAngles; ++a) {
        const auto ua = static_cast<std::size_t>(a);
        const double o = p.outer[ua];
        edge[ua] = lerp(o, 1.0, t);
        back[ua] = (t > 0.0 && o > 0.0) ? o / edge[ua] : 1.0;
        const double tail = t < 1.0 ? p.tip[ua] / back[ua] : 0.0;
        far = std::max({far, tail, t > 0.0 ? edge[ua] : 0.0});
    }
    // 濃さ (新しい距離で)。縁の中は丸みの分だけ穴を埋め、縁の外 (ぼけた縁) は丸みの分だけ薄くする
    auto value_at = [&](int a, double r) {
        const auto ua = static_cast<std::size_t>(a);
        const double k = r * back[ua] / p.span * n - 0.5;
        const float* line = &p.value[ua * static_cast<std::size_t>(n)];
        double v = 0.0;
        if (k < 0.0) {
            v = line[0];
        } else if (k < n) {
            const int i = static_cast<int>(k);
            v = lerp(line[i], i + 1 < n ? line[i + 1] : 0.0, k - i);
        }
        if (t <= 0.0) return v;
        return r < edge[ua] ? lerp(v, 1.0, t) : v * (1.0 - t);
    };

    // 中心から外へ足していく (輪の面積は dT² なので、T² で足す)。表の 1 段を 2 つ (極座標の細かさ) に分ける
    constexpr int kSub = 2;
    const int rows = kIrisShapeRadii, cols = kIrisShapeAngles + 1;
    s.table.resize(static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols) * 2);
    double area = 0.0;  // 面積 / π (単位は元の形と同じ面積の円)
    for (int a = 0; a < kIrisShapeAngles; ++a) {
        double sum = 0.0;  // ∫ 2 S t dt (t は 0〜1)
        for (int j = 0; j < rows; ++j) {
            const double v = static_cast<double>(j) / (rows - 1);
            if (j > 0) {
                const double v0 = static_cast<double>(j - 1) / (rows - 1);
                for (int k = 0; k < kSub; ++k) {
                    const double r0 = lerp(v0, v, static_cast<double>(k) / kSub), r1 = lerp(v0, v, static_cast<double>(k + 1) / kSub);
                    sum += value_at(a, 0.5 * (r0 + r1) * far) * (r1 * r1 - r0 * r0);
                }
            }
            const double here = value_at(a, v * far);
            const std::size_t i = (static_cast<std::size_t>(j) * static_cast<std::size_t>(cols) + static_cast<std::size_t>(a)) * 2;
            s.table[i] = unorm16(j > 0 ? sum / (v * v) : here);
            s.table[i + 1] = unorm16(here);
        }
        area += sum * far * far / kIrisShapeAngles;
    }
    for (int j = 0; j < rows; ++j) {  // 端 (360°) は 0° と同じ
        const std::size_t i = static_cast<std::size_t>(j) * static_cast<std::size_t>(cols) * 2;
        for (std::size_t c = 0; c < 2; ++c) s.table[i + static_cast<std::size_t>(kIrisShapeAngles) * 2 + c] = s.table[i + c];
    }
    if (!(area > 1e-9)) return IrisShape{};
    s.reach = std::min(far / std::sqrt(area), kIrisShapeMaxReach);
    return s;
}

IrisShapeSample iris_shape_at(const IrisShape& s, double turn, double v) {
    if (s.empty()) return {};
    const int cols = kIrisShapeAngles + 1;
    const double x = (turn - std::floor(turn)) * kIrisShapeAngles;
    const double y = std::clamp(v, 0.0, 1.0) * (kIrisShapeRadii - 1);
    const int ix = std::min(static_cast<int>(x), kIrisShapeAngles - 1), iy = std::min(static_cast<int>(y), kIrisShapeRadii - 2);
    auto get = [&](int cx, int cy, std::size_t c) {
        return s.table[(static_cast<std::size_t>(cy) * static_cast<std::size_t>(cols) + static_cast<std::size_t>(cx)) * 2 + c] / 65535.0;
    };
    auto mix = [&](std::size_t c) {
        return lerp(lerp(get(ix, iy, c), get(ix + 1, iy, c), x - ix), lerp(get(ix, iy + 1, c), get(ix + 1, iy + 1, c), x - ix), y - iy);
    };
    IrisShapeSample r{mix(0), mix(1)};
    if (v > 1.0) r = {r.mean / (v * v), 0.0};
    return r;
}

}  // namespace deepglow
