#include "deepglow/plan.hpp"

#include <algorithm>
#include <cmath>

namespace deepglow {

Size expanded_size(Size src, int margin) {
    const int m = std::max(margin, 0);
    return {src.width + 2 * m, src.height + 2 * m};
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

int dispatch_count(int n, int group) {
    if (n <= 0 || group <= 0) return 0;
    return (n + group - 1) / group;
}

}  // namespace deepglow
