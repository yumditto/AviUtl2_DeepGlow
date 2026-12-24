#include "deepglow/color_space.hpp"

#include <algorithm>
#include <cmath>

namespace deepglow {
namespace {

struct Primaries {
    double rx, ry, gx, gy, bx, by, wx, wy;
};
constexpr Primaries kSrgb{0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290};
constexpr Primaries kP3{0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
constexpr Primaries kRec2020{0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
constexpr Primaries kAp1{0.713, 0.293, 0.165, 0.830, 0.128, 0.044, 0.32168, 0.33767};

using M3 = double[3][3];

void mul(const M3& a, const M3& b, M3& out) {
    double t[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out[i][j] = t[i][j];
}

void inverse(const M3& m, M3& out) {
    const double a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0], h = m[2][1],
                 k = m[2][2];
    const double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    const double r = 1.0 / det;
    out[0][0] = (e * k - f * h) * r;
    out[0][1] = (c * h - b * k) * r;
    out[0][2] = (b * f - c * e) * r;
    out[1][0] = (f * g - d * k) * r;
    out[1][1] = (a * k - c * g) * r;
    out[1][2] = (c * d - a * f) * r;
    out[2][0] = (d * h - e * g) * r;
    out[2][1] = (b * g - a * h) * r;
    out[2][2] = (a * e - b * d) * r;
}

// RGB → XYZ
void rgb_to_xyz(const Primaries& p, M3& out) {
    const double xr = p.rx / p.ry, zr = (1 - p.rx - p.ry) / p.ry;
    const double xg = p.gx / p.gy, zg = (1 - p.gx - p.gy) / p.gy;
    const double xb = p.bx / p.by, zb = (1 - p.bx - p.by) / p.by;
    M3 m = {{xr, xg, xb}, {1, 1, 1}, {zr, zg, zb}};
    M3 inv;
    inverse(m, inv);
    const double wx = p.wx / p.wy, wz = (1 - p.wx - p.wy) / p.wy;
    double s[3];
    for (int i = 0; i < 3; ++i) s[i] = inv[i][0] * wx + inv[i][1] * 1.0 + inv[i][2] * wz;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out[i][j] = m[i][j] * s[j];
}

// 白色点の変換 (Bradford)
void adapt(double sx, double sy, double dx, double dy, M3& out) {
    const M3 b = {{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}};
    M3 bi;
    inverse(b, bi);
    const double ws[3] = {sx / sy, 1.0, (1 - sx - sy) / sy}, wd[3] = {dx / dy, 1.0, (1 - dx - dy) / dy};
    double cs[3], cd[3];
    for (int i = 0; i < 3; ++i) {
        cs[i] = b[i][0] * ws[0] + b[i][1] * ws[1] + b[i][2] * ws[2];
        cd[i] = b[i][0] * wd[0] + b[i][1] * wd[1] + b[i][2] * wd[2];
    }
    M3 d = {{cd[0] / cs[0], 0, 0}, {0, cd[1] / cs[1], 0}, {0, 0, cd[2] / cs[2]}};
    M3 t;
    mul(d, b, t);
    mul(bi, t, out);
}

// src の RGB → dst の RGB
void convert(const Primaries& src, const Primaries& dst, M3& out) {
    M3 a, b, bi, cat, t;
    rgb_to_xyz(src, a);
    rgb_to_xyz(dst, b);
    inverse(b, bi);
    adapt(src.wx, src.wy, dst.wx, dst.wy, cat);
    mul(cat, a, t);
    mul(bi, t, out);
}

void luma_of(const Primaries& p, double out[3]) {
    M3 m;
    rgb_to_xyz(p, m);
    for (int i = 0; i < 3; ++i) out[i] = m[1][i];
}

}  // namespace

ColorSpace make_color_space(InputSpace in, WorkSpace work, double gamma) {
    ColorSpace cs;
    const Primaries* prim = &kSrgb;
    switch (in) {
        case InputSpace::Srgb: break;
        case InputSpace::Rec709: cs.transfer = 1; cs.gamma = 2.4; break;
        case InputSpace::DisplayP3: prim = &kP3; break;
        case InputSpace::Rec2020: cs.transfer = 1; cs.gamma = 2.4; prim = &kRec2020; break;
        case InputSpace::LinearSrgb: cs.transfer = 2; break;
        case InputSpace::Gamma: cs.transfer = 1; cs.gamma = std::isfinite(gamma) ? std::clamp(gamma, kMinGamma, kMaxGamma) : 2.2; break;
        case InputSpace::Raw:  // 値のまま計算 (計算の色空間も使わない。輝度の係数は sRGB の原色から)
            cs.transfer = 2;
            luma_of(kSrgb, cs.luma_in);
            luma_of(kSrgb, cs.luma_w);
            return cs;
    }
    luma_of(*prim, cs.luma_in);
    const Primaries* wp = work == WorkSpace::Rec2020 ? &kRec2020 : (work == WorkSpace::AcesCg ? &kAp1 : prim);
    luma_of(*wp, cs.luma_w);
    if (wp != prim) {
        cs.matrix = true;
        convert(*prim, *wp, cs.to);
        inverse(cs.to, cs.from);
    }
    return cs;
}

double cs_decode(const ColorSpace& cs, double v) {
    v = std::max(v, 0.0);
    if (cs.transfer == 0) return srgb_to_linear(v);
    if (cs.transfer == 1) return std::pow(v, cs.gamma);
    return v;
}

double cs_encode(const ColorSpace& cs, double v) {
    v = std::max(v, 0.0);
    if (cs.transfer == 0) return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
    if (cs.transfer == 1) return std::pow(v, 1.0 / cs.gamma);
    return v;
}

Rgb cs_to_work(const ColorSpace& cs, const Rgb& c) {
    if (!cs.matrix) return c;
    const auto& m = cs.to;
    return {m[0][0] * c.r + m[0][1] * c.g + m[0][2] * c.b, m[1][0] * c.r + m[1][1] * c.g + m[1][2] * c.b,
            m[2][0] * c.r + m[2][1] * c.g + m[2][2] * c.b};
}

Rgb cs_from_work(const ColorSpace& cs, const Rgb& c) {
    if (!cs.matrix) return c;
    const auto& m = cs.from;
    return {m[0][0] * c.r + m[0][1] * c.g + m[0][2] * c.b, m[1][0] * c.r + m[1][1] * c.g + m[1][2] * c.b,
            m[2][0] * c.r + m[2][1] * c.g + m[2][2] * c.b};
}

Rgb cs_color8(const ColorSpace& cs, unsigned char r, unsigned char g, unsigned char b) {
    return cs_to_work(cs, {cs_decode(cs, r / 255.0), cs_decode(cs, g / 255.0), cs_decode(cs, b / 255.0)});
}

}  // namespace deepglow
