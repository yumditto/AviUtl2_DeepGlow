// 絞りの形を画像から作る (1.8.0)。説明は iris_shape.hpp
#include "deepglow/iris_shape.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "deepglow/color.hpp"

namespace deepglow {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kFaint = 0.02f;        // これ以下の濃さは形に入れない (画像の汚れで大きさが変わらないように)
constexpr float kFaintLight = 0.005f;  // 明るさを形にするとき (リニアなので、暗い模様ほど小さい値になる)

// 範囲を f × f 画素ずつにまとめて読む (大きい画像は間を飛ばして平均する)
IrisCells reduce(const PixelRect& r, int f, int image_width, const std::function<void(int, float*)>& read_row) {
    const int step = std::max(1, f / 2);
    IrisCells c;
    const Size size = iris_cell_size(r, f);
    c.width = size.width;
    c.height = size.height;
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

// sRGB の値 (0〜1) → リニア。画素の数だけ引くので表にしておく
float to_light(float v) {
    static const std::vector<float> table = [] {
        std::vector<float> t(4096);
        for (std::size_t i = 0; i < t.size(); ++i) t[i] = static_cast<float>(srgb_to_linear(static_cast<double>(i) / 4095.0));
        return t;
    }();
    return table[static_cast<std::size_t>((v > 0.0f ? std::min(v, 1.0f) : 0.0f) * 4095.0f + 0.5f)];  // NaN は 0
}

// 画素の色 → 形の濃さ。決め方は画像全体で 1 回だけ決める
struct Rule {
    enum class By { Alpha, Difference, Brightness };
    By by = By::Alpha;
    std::array<float, 3> back{};
    float peak = 0.0f;
    float raw(const std::array<float, 4>& p) const {
        if (by == By::Alpha) return p[3];
        if (by == By::Brightness) return 0.2126f * to_light(p[0]) + 0.7152f * to_light(p[1]) + 0.0722f * to_light(p[2]);
        float d = 0.0f;
        for (std::size_t k = 0; k < 3; ++k) d = std::max(d, std::fabs(p[k] - back[k]));
        return d;
    }
    float at(const std::array<float, 4>& p) const {
        const float v = raw(p) / peak;
        // 背景との差は、背景のわずかなむら (JPEG の汚れなど) を切る
        const float s = by == By::Difference ? (v - 0.1f) / 0.8f : v;
        return s <= (by == By::Brightness ? kFaintLight : kFaint) ? 0.0f : std::min(s, 1.0f);
    }
};

bool find_rule(const IrisCells& c, IrisMaskSource source, bool plain_is_shape, Rule& rule) {
    rule.by = source == IrisMaskSource::Brightness ? Rule::By::Brightness : Rule::By::Alpha;
    if (source == IrisMaskSource::Auto) {
        float lowest = 1.0f;
        for (const auto& p : c.rgba) lowest = std::min(lowest, p[3]);
        if (!(lowest < 0.5f)) rule.by = Rule::By::Difference;
    }
    if (rule.by == Rule::By::Difference) {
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
    const auto find_peak = [&] {
        rule.peak = 0.0f;
        for (const auto& p : c.rgba) rule.peak = std::max(rule.peak, rule.raw(p));
        return rule.peak >= (rule.by == Rule::By::Difference ? 0.1f : rule.by == Rule::By::Brightness ? 1e-3f : kFaint);
    };
    if (find_peak()) return true;
    if (rule.by != Rule::By::Difference || !plain_is_shape) return false;
    rule.by = Rule::By::Alpha;  // 背景と違う所が無い = 全体で 1 つの四角
    return find_peak();
}

double lerp(double a, double b, double t) { return a + (b - a) * t; }

// 0〜1 → 0〜65535 (四捨五入)
std::uint16_t unorm16(double v) { return static_cast<std::uint16_t>(static_cast<int>(std::clamp(v, 0.0, 1.0) * 65535.0 + 0.5)); }

}  // namespace

int iris_cell_scale(int width, int height) { return std::max(1, (std::max(width, height) + kIrisMaskSize - 1) / kIrisMaskSize); }

Size iris_cell_size(const PixelRect& area, int f) { return {(area.x1 - area.x0 + f - 1) / f, (area.y1 - area.y0 + f - 1) / f}; }

IrisMask iris_mask(int width, int height, const IrisCellReader& read, IrisMaskSource source, bool plain_is_shape) {
    IrisMask m;
    if (width <= 0 || height <= 0) return m;
    PixelRect area{0, 0, width, height};
    Rule rule;
    for (int pass = 0; pass < 2; ++pass) {
        const int f = iris_cell_scale(area.x1 - area.x0, area.y1 - area.y0);
        IrisCells c;
        if (!read(area, f, c) || c.rgba.empty()) return IrisMask{};
        if (pass == 0 && !find_rule(c, source, plain_is_shape, rule)) return m;
        PixelRect box{c.width, c.height, 0, 0};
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
        if (pass == 1 || f == 1 || 4 * std::max(box.x1 - box.x0, box.y1 - box.y0) > 3 * std::max(c.width, c.height)) break;
        const PixelRect a = area;
        area = {std::max(a.x0, a.x0 + (box.x0 - 1) * f), std::max(a.y0, a.y0 + (box.y0 - 1) * f),
                std::min(a.x1, a.x0 + (box.x1 + 1) * f), std::min(a.y1, a.y0 + (box.y1 + 1) * f)};
    }
    return m;
}

IrisMask iris_mask_from_image(int width, int height, const std::function<void(int y, float* rgba)>& read_row, IrisMaskSource source) {
    return iris_mask(width, height, [&](const PixelRect& area, int f, IrisCells& out) {
        out = reduce(area, f, width, read_row);
        return true;
    }, source);
}

IrisPolar iris_polar(const IrisMask& mask) {
    IrisPolar p;
    if (mask.empty()) return p;
    const int w = mask.width, h = mask.height;
    double sum = 0.0, cx = 0.0, cy = 0.0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double v = mask.value[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            sum += v;
            cx += v * (x + 0.5);
            cy += v * (y + 0.5);
        }
    if (!(sum > 0.0)) return p;
    cx /= sum;
    cy /= sum;
    // 周りに 0 の枠を付けて写す (線形補間が画像の外を読んでも 0)
    const auto stride = static_cast<std::size_t>(w) + 2;
    std::vector<float> field(stride * (static_cast<std::size_t>(h) + 2), 0.0f);
    double far = 0.0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float v = mask.value[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            field[(static_cast<std::size_t>(y) + 1) * stride + static_cast<std::size_t>(x) + 1] = v;
            if (v > 0.0f) far = std::max(far, std::hypot(x + 0.5 - cx, y + 0.5 - cy));
        }
    far += 1.0;  // 線形補間でにじむ分
    const double unit = std::sqrt(sum / kPi);  // 同じ面積の円の半径 (画素)

    constexpr auto kAngles = static_cast<std::size_t>(kIrisShapeAngles);
    p.steps = 2 * kIrisShapeRadii;
    p.span = far / unit;
    const auto steps = static_cast<std::size_t>(p.steps);
    p.value.resize(kAngles * (steps + 1));  // 最後の 1 列 (いちばん遠い所の外) は 0
    p.outer.assign(kAngles, 0.0f);
    p.tip.assign(kAngles, 0.0f);
    std::vector<double> at(steps);
    for (int k = 0; k < p.steps; ++k) at[static_cast<std::size_t>(k)] = (k + 0.5) / p.steps * far;
    // 角度ごとに中心から外へ読み、kBlock 本ごとに [距離][角度] の並びへ写す (1 本ずつ写すとメモリを飛び飛びに書いて遅い)
    constexpr std::size_t kBlock = 16;
    static_assert(kAngles % kBlock == 0);
    std::vector<float> lines(kBlock * steps);
    const double right = w + 1.0, bottom = h + 1.0;
    for (std::size_t a0 = 0; a0 < kAngles; a0 += kBlock) {
        std::fill(lines.begin(), lines.end(), 0.0f);
        for (std::size_t b = 0; b < kBlock; ++b) {
            const double th = 2.0 * kPi * static_cast<double>(a0 + b) / kIrisShapeAngles;
            const double dx = std::cos(th), dy = std::sin(th);
            float* line = &lines[b * steps];
            int last = p.steps - 1;  // これより外は 0
            for (int k = 0; k < p.steps; ++k) {
                const double r = at[static_cast<std::size_t>(k)];
                const double x = cx + dx * r + 0.5, y = cy + dy * r + 0.5;  // 枠付きの画像の、画素の中心を 0 とした位置
                if (!(x >= 0.0 && y >= 0.0 && x < right && y < bottom)) {   // 画像を出た (中心は画像の中なので、もう戻らない)
                    last = k - 1;
                    break;
                }
                const auto ix = static_cast<int>(x), iy = static_cast<int>(y);
                const double fx = x - ix, fy = y - iy;
                const float* q = &field[static_cast<std::size_t>(iy) * stride + static_cast<std::size_t>(ix)];
                line[k] = static_cast<float>(lerp(lerp(q[0], q[1], fx), lerp(q[stride], q[stride + 1], fx), fy));
            }
            for (int k = last; k >= 0; --k) {
                if (line[k] <= 0.0f) continue;
                p.tip[a0 + b] = static_cast<float>(std::min((k + 1.5) / p.steps, 1.0) * p.span);
                break;
            }
            for (int k = last; k >= 0; --k) {
                if (line[k] < 0.5f) continue;
                const double next = k + 1 < p.steps ? line[k + 1] : 0.0;  // 濃さ 0.5 を横切る所
                const double edge = k + 0.5 + (line[k] - 0.5) / std::max(line[k] - next, 1e-6);
                p.outer[a0 + b] = static_cast<float>(std::min(edge / p.steps, 1.0) * p.span);
                break;
            }
        }
        for (std::size_t k = 0; k < steps; ++k) {
            float* out = &p.value[k * kAngles + a0];
            for (std::size_t b = 0; b < kBlock; ++b) out[b] = lines[b * steps + k];
        }
    }
    return p;
}

IrisShape make_iris_shape(const IrisPolar& p, double roundness) {
    IrisShape s;
    if (p.empty()) return s;
    const double t = std::isfinite(roundness) ? std::clamp(roundness, 0.0, 1.0) : 0.0;
    const int n = p.steps;
    constexpr auto kAngles = static_cast<std::size_t>(kIrisShapeAngles);

    // 角度ごとの伸び縮み (元の距離 = 新しい距離 × back)。縁までの距離を円 (1) に近づける
    std::vector<double> edge(kAngles), back(kAngles);
    double far = 0.0;
    for (std::size_t a = 0; a < kAngles; ++a) {
        const double o = p.outer[a];
        edge[a] = lerp(o, 1.0, t);
        back[a] = (t > 0.0 && o > 0.0) ? o / edge[a] : 1.0;
        const double tail = t < 1.0 ? p.tip[a] / back[a] : 0.0;
        far = std::max({far, tail, t > 0.0 ? edge[a] : 0.0});
    }
    // 中心から r の所の、すべての角度の濃さ (新しい距離で)。
    // 縁の中は丸みの分だけ穴を埋め、縁の外 (ぼけた縁) は丸みの分だけ薄くする
    std::vector<double> ring(kAngles);
    const float* const cells = p.value.data();
    const double end = n;
    const auto read_ring = [&](double r) {
        if (t <= 0.0) {  // 伸び縮みしないので、読む所はどの角度でも同じ
            const double k = std::clamp(r / p.span * n - 0.5, 0.0, end);
            const int i = std::min(static_cast<int>(k), n - 1);
            const double f = k - i;
            const float *v0 = cells + static_cast<std::size_t>(i) * kAngles, *v1 = v0 + kAngles;
            for (std::size_t a = 0; a < kAngles; ++a) ring[a] = lerp(v0[a], v1[a], f);
            return;
        }
        for (std::size_t a = 0; a < kAngles; ++a) {
            const double k = std::clamp(r * back[a] / p.span * n - 0.5, 0.0, end);
            const int i = std::min(static_cast<int>(k), n - 1);
            const float* v0 = cells + static_cast<std::size_t>(i) * kAngles + a;
            const double v = lerp(v0[0], v0[kAngles], k - i);
            ring[a] = r < edge[a] ? lerp(v, 1.0, t) : v * (1.0 - t);
        }
    };

    // 中心から外へ足していく (輪の面積は dT² なので、T² で足す)。表の 1 段を 2 つ (極座標の細かさ) に分ける
    constexpr int kSub = 2;
    const int rows = kIrisShapeRadii;
    constexpr std::size_t kCols = kAngles + 1;
    s.table.resize(static_cast<std::size_t>(rows) * kCols * 2);
    std::vector<double> sum(kAngles, 0.0);  // ∫ 2 S t dt (t は 0〜1)
    for (int j = 0; j < rows; ++j) {
        const double v = static_cast<double>(j) / (rows - 1);
        if (j > 0) {
            const double v0 = static_cast<double>(j - 1) / (rows - 1);
            for (int k = 0; k < kSub; ++k) {
                const double r0 = lerp(v0, v, static_cast<double>(k) / kSub), r1 = lerp(v0, v, static_cast<double>(k + 1) / kSub);
                const double band = r1 * r1 - r0 * r0;
                read_ring(0.5 * (r0 + r1) * far);
                for (std::size_t a = 0; a < kAngles; ++a) sum[a] += ring[a] * band;
            }
        }
        read_ring(v * far);
        std::uint16_t* out = &s.table[static_cast<std::size_t>(j) * kCols * 2];
        const double inside = v * v;
        for (std::size_t a = 0; a < kAngles; ++a) {
            out[a * 2] = unorm16(j > 0 ? sum[a] / inside : ring[a]);
            out[a * 2 + 1] = unorm16(ring[a]);
        }
        for (std::size_t c = 0; c < 2; ++c) out[kAngles * 2 + c] = out[c];  // 端 (360°) は 0° と同じ
    }
    double area = 0.0;  // 面積 / π (単位は元の形と同じ面積の円)
    for (const double v : sum) area += v * far * far / kIrisShapeAngles;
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
