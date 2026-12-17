#include "deepglow/mask.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace deepglow {
namespace {

double safe_scale(double s) {
    if (!std::isfinite(s)) return 1.0;
    if (std::fabs(s) < 1e-4) return s < 0.0 ? -1e-4 : 1e-4;
    return s;
}
double finite_or(double v, double f) { return std::isfinite(v) ? v : f; }

}  // namespace

MaskMap make_mask_map(Size canvas, Size mask, const MaskPlacement& p) {
    MaskMap map;
    const double th = finite_or(p.rot_deg, 0.0) * std::numbers::pi / 180.0;
    const double c = std::cos(th), s = std::sin(th);
    const double isx = 1.0 / safe_scale(p.scale_x), isy = 1.0 / safe_scale(p.scale_y);
    // M = S^-1 R(-θ)
    map.m[0] = static_cast<float>(isx * c);
    map.m[1] = static_cast<float>(isx * s);
    map.m[2] = static_cast<float>(-isy * s);
    map.m[3] = static_cast<float>(isy * c);
    map.c[0] = static_cast<float>(canvas.width * 0.5 + finite_or(p.offset_x, 0.0));
    map.c[1] = static_cast<float>(canvas.height * 0.5 + finite_or(p.offset_y, 0.0));
    map.c[2] = static_cast<float>(mask.width * 0.5);
    map.c[3] = static_cast<float>(mask.height * 0.5);
    map.s[0] = mask.width > 0 ? 1.0f / static_cast<float>(mask.width) : 0.0f;
    map.s[1] = mask.height > 0 ? 1.0f / static_cast<float>(mask.height) : 0.0f;
    return map;
}

MaskPlacement relative_placement(const ObjectPose& self, const ObjectPose& mask) {
    MaskPlacement p;
    const double th = -finite_or(self.rz, 0.0) * std::numbers::pi / 180.0;  // 自分の回転を打ち消す
    const double c = std::cos(th), s = std::sin(th);
    const double dx = finite_or(mask.x, 0.0) - finite_or(self.x, 0.0);
    const double dy = finite_or(mask.y, 0.0) - finite_or(self.y, 0.0);
    const double ssx = safe_scale(self.sx), ssy = safe_scale(self.sy);
    p.offset_x = (c * dx - s * dy) / ssx;
    p.offset_y = (s * dx + c * dy) / ssy;
    p.scale_x = safe_scale(mask.sx) / ssx;
    p.scale_y = safe_scale(mask.sy) / ssy;
    p.rot_deg = finite_or(mask.rz, 0.0) - finite_or(self.rz, 0.0);
    return p;
}

MaskPlacement fit_placement(Size canvas, Size image, ImageFit fit, double scale) {
    MaskPlacement p;
    double k = std::isfinite(scale) && scale > 0.0 ? scale : 1.0;
    if (fit == ImageFit::Cover && image.width > 0 && image.height > 0) {
        k *= std::max(static_cast<double>(canvas.width) / image.width, static_cast<double>(canvas.height) / image.height);
    }
    p.scale_x = p.scale_y = k;
    return p;
}

void mask_uv(const MaskMap& map, double x, double y, double& u, double& v) {
    const double px = x - map.c[0], py = y - map.c[1];
    u = (map.m[0] * px + map.m[1] * py + map.c[2]) * map.s[0];
    v = (map.m[2] * px + map.m[3] * py + map.c[3]) * map.s[1];
}

}  // namespace deepglow
