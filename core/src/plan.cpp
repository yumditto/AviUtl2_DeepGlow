#include "deepglow/plan.hpp"

#include <algorithm>
#include <cmath>

namespace deepglow {

Size expanded_size(Size src, int margin) {
    const int m = std::max(margin, 0);
    return {src.width + 2 * m, src.height + 2 * m};
}

Size expanded_size(Size src, Margin margin) {
    return {src.width + 2 * std::max(margin.x, 0), src.height + 2 * std::max(margin.y, 0)};
}

int clamp_margin(int requested, Size src, int max_size) {
    if (requested <= 0 || src.width <= 0 || src.height <= 0) return 0;
    const int longest = std::max(src.width, src.height);
    if (longest >= max_size) return 0;
    const int room = (max_size - longest) / 2;
    return std::min(requested, room);
}

int glow_margin(double radius_px, Size src, double tail_factor, int max_size) {
    if (!(radius_px > 0.0) || !(tail_factor > 0.0)) return 0;
    const double want = std::ceil(radius_px * tail_factor);
    const int req = want >= static_cast<double>(max_size) ? max_size : static_cast<int>(want);
    return clamp_margin(req, src, max_size);
}

int pyramid_levels(double radius_px, Size src, double base_sigma) {
    if (src.width <= 0 || src.height <= 0) return 1;
    // 短い辺が 2px 以上残る段まで
    int by_size = 1;
    for (int shortest = std::min(src.width, src.height); (shortest >> by_size) >= 2 && by_size < kMaxLevels; ++by_size) {
    }
    if (!(radius_px > base_sigma) || !(base_sigma > 0.0)) return 1;
    const int by_radius = static_cast<int>(std::ceil(std::log2(radius_px / base_sigma))) + 1;
    return std::clamp(by_radius, 1, std::min(by_size, kMaxLevels));
}

std::vector<Size> pyramid_sizes(Size src, int levels) {
    std::vector<Size> out;
    if (src.width <= 0 || src.height <= 0 || levels <= 0) return out;
    const int n = std::min(levels, kMaxLevels);
    out.reserve(static_cast<std::size_t>(n));
    Size s = src;
    for (int i = 0; i < n; ++i) {
        out.push_back(s);
        s = {std::max(1, (s.width + 1) / 2), std::max(1, (s.height + 1) / 2)};
    }
    return out;
}

Size even_size(Size s) { return {(s.width + 1) / 2 * 2, (s.height + 1) / 2 * 2}; }

Pyramid make_pyramid(Size work, double center_x, double center_y, int levels) {
    Pyramid p;
    if (work.width <= 0 || work.height <= 0 || levels <= 0) return p;
    const int n = std::min(levels, kMaxLevels);
    Size s = work;
    double cx = center_x, cy = center_y;
    int ox = 0, oy = 0;
    for (int i = 0; i < n; ++i) {
        p.size.push_back(s);
        p.cx.push_back(cx);
        p.cy.push_back(cy);
        p.ox.push_back(ox);
        p.oy.push_back(oy);
        // 次の段: 中心を四捨五入した整数が奇数なら 1px 左 (上) に広げてから半分にする
        ox = -(static_cast<int>(std::floor(cx + 0.5)) & 1);
        oy = -(static_cast<int>(std::floor(cy + 0.5)) & 1);
        s = {std::max(1, (s.width - ox + 1) / 2), std::max(1, (s.height - oy + 1) / 2)};
        cx = (cx - ox) * 0.5;
        cy = (cy - oy) * 0.5;
    }
    return p;
}

void level_uv_map(const Pyramid& p, int level, float s[4]) {
    if (p.size.empty()) {
        s[0] = s[1] = s[2] = s[3] = 0.0f;
        return;
    }
    const auto l = static_cast<std::size_t>(std::clamp(level, 0, static_cast<int>(p.size.size()) - 1));
    const double k = std::ldexp(1.0, -static_cast<int>(l));
    const double w = p.size[l].width, h = p.size[l].height;
    s[0] = static_cast<float>(k / w);
    s[1] = static_cast<float>(k / h);
    s[2] = static_cast<float>((p.cx[l] - p.cx[0] * k) / w);
    s[3] = static_cast<float>((p.cy[l] - p.cy[0] * k) / h);
}

PixelRect full_rect(Size s) { return {0, 0, std::max(s.width, 0), std::max(s.height, 0)}; }

PixelRect expand_rect(PixelRect r, int bx, int by, Size bounds) {
    if (r.empty()) return {};
    PixelRect o{std::max(r.x0 - bx, 0), std::max(r.y0 - by, 0), std::min(r.x1 + bx, bounds.width), std::min(r.y1 + by, bounds.height)};
    return o.empty() ? PixelRect{} : o;
}

PixelRect expand_rect(PixelRect r, int by, Size bounds) { return expand_rect(r, by, by, bounds); }

namespace {
// floor(a / 2) と ceil(a / 2) (負の数でも)
int floor_half(int a) { return a >= 0 ? a / 2 : -((-a + 1) / 2); }
int ceil_half(int a) { return -floor_half(-a); }
}  // namespace

PixelRect down_rect(PixelRect r, int ox, int oy, Size dst) {
    if (r.empty()) return {};
    // 段 i の画素 k が段 i-1 の [2k + o - 2, 2k + o + 3] を読み、そこが [a, b) と重なる k: (a - o - 3) / 2 <= k <= (b + 1 - o) / 2
    PixelRect o{ceil_half(r.x0 - ox - 3) - 1, ceil_half(r.y0 - oy - 3) - 1, floor_half(r.x1 + 1 - ox) + 2,
                floor_half(r.y1 + 1 - oy) + 2};
    return expand_rect(o, 0, dst);
}

std::vector<PixelRect> level_rects(const Pyramid& p, PixelRect r0) {
    std::vector<PixelRect> out;
    if (p.size.empty()) return out;
    out.push_back(expand_rect(r0, 0, p.size[0]));
    for (std::size_t i = 1; i < p.size.size(); ++i) out.push_back(down_rect(out.back(), p.ox[i], p.oy[i], p.size[i]));
    return out;
}

int dispatch_count(int n, int group) {
    if (n <= 0 || group <= 0) return 0;
    return (n + group - 1) / group;
}

}  // namespace deepglow
