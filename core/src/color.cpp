#include "deepglow/color.hpp"

#include <algorithm>
#include <cmath>

namespace deepglow {

double srgb_to_linear(double v) {
    if (!std::isfinite(v) || v <= 0.0) return 0.0;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

Rgb srgb8_to_linear(unsigned char r, unsigned char g, unsigned char b) {
    return {srgb_to_linear(r / 255.0), srgb_to_linear(g / 255.0), srgb_to_linear(b / 255.0)};
}

Rgb sample_gradient(std::vector<GradientStop> stops, double t) {
    if (stops.empty()) return {1.0, 1.0, 1.0};
    std::stable_sort(stops.begin(), stops.end(),
                     [](const GradientStop& a, const GradientStop& b) { return a.position < b.position; });
    t = std::clamp(std::isfinite(t) ? t : 0.0, 0.0, 1.0);
    if (t <= stops.front().position) return stops.front().color;
    if (t >= stops.back().position) return stops.back().color;
    for (std::size_t i = 1; i < stops.size(); ++i) {
        const GradientStop& a = stops[i - 1];
        const GradientStop& b = stops[i];
        if (t <= b.position) {
            const double span = b.position - a.position;
            const double f = span > 1e-12 ? (t - a.position) / span : 1.0;
            return {a.color.r + (b.color.r - a.color.r) * f, a.color.g + (b.color.g - a.color.g) * f,
                    a.color.b + (b.color.b - a.color.b) * f};
        }
    }
    return stops.back().color;
}

}  // namespace deepglow
