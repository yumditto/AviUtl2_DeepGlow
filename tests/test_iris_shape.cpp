// 絞りの形を画像から作る (1.8.0) のテスト
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "deepglow/glow_plan.hpp"
#include "deepglow/iris_shape.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
constexpr double kPi = std::numbers::pi;

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

// 式で決めた形を描く (4x4 で縁をなめらかに)。inside は画像の px
template <class F>
IrisMask draw(int w, int h, F inside) {
    IrisMask m;
    m.width = w;
    m.height = h;
    m.value.resize(static_cast<std::size_t>(w * h));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int n = 0;
            for (int a = 0; a < 4; ++a)
                for (int b = 0; b < 4; ++b) n += inside(x + (b + 0.5) / 4, y + (a + 0.5) / 4) ? 1 : 0;
            m.value[static_cast<std::size_t>(y * w + x)] = static_cast<float>(n) / 16.0f;
        }
    return m;
}

// 角が真上の正 n 角形 (外接円の半径 r)
bool in_polygon(double x, double y, int n, double r) {
    double u = (std::atan2(y, x) + 0.5 * kPi) / (2.0 * kPi / n);
    u -= std::floor(u);
    const double psi = (u - 0.5) * 2.0 * kPi / n;
    return std::hypot(x, y) < r * std::cos(kPi / n) / std::cos(psi);
}

IrisMask polygon(int n, double r = 200.0) {
    return draw(480, 480, [&](double x, double y) { return in_polygon(x - 240, y - 240, n, r); });
}

IrisPlan plan_of(const IrisSettings& iris, double radius) {
    GlowSettings s;
    s.radius = radius;
    s.mode = GlowMode::Iris;
    s.iris = iris;
    return make_glow_plan(s, {640, 360}, false).iris;
}

// 1 画素ごとに色を決めた画像を読ませる
template <class F>
IrisMask from_image(int w, int h, F color) {
    return iris_mask_from_image(w, h, [&](int y, float* row) {
        for (int x = 0; x < w; ++x) {
            const std::array<float, 4> c = color(x, y);
            for (std::size_t k = 0; k < 4; ++k) row[static_cast<std::size_t>(x) * 4 + k] = c[k];
        }
    });
}
}  // namespace

TEST_CASE("iris_shape: 多角形の画像は、羽根の数で作った絞りと同じ光になる") {
    for (int n : {3, 5, 6, 8}) {
        const auto shape = make_iris_shape(iris_polar(polygon(n)), 0.0);
        CHECK(near(shape.reach, iris_circumradius(n, 0.0), 0.02));
        for (double rot : {0.0, 25.0}) {
            IrisSettings poly;
            poly.blades = n;
            poly.rotation_deg = rot;
            poly.edge = 0.0;
            IrisSettings img = poly;
            img.image_reach = shape.reach;
            const auto a = plan_of(poly, 120.0), b = plan_of(img, 120.0);
            CHECK(a.enabled && b.enabled && b.image && !a.image);
            CHECK(a.level == b.level);
            double diff = 0.0, total = 0.0;
            for (int y = -a.extent; y <= a.extent; y += 3)
                for (int x = -a.extent; x <= a.extent; x += 3) {
                    const double ka = iris_kernel_at(a, x, y)[1], kb = iris_image_kernel_at(b, shape, x, y)[1];
                    diff += std::fabs(ka - kb);
                    total += ka;
                }
            CHECK(total > 0.0);
            CHECK(diff < 2e-3 * total);
        }
    }
}

TEST_CASE("iris_shape: 核の合計は帯の光の量と同じ (穴のある形・縁のぼけた形でも)") {
    const auto ring = draw(400, 400, [](double x, double y) {
        const double r = std::hypot(x - 200, y - 200);
        return r < 180 && r > 90;
    });
    auto soft = draw(300, 300, [](double x, double y) { return std::hypot(x - 150, y - 150) < 140; });
    for (int y = 0; y < 300; ++y)
        for (int x = 0; x < 300; ++x)
            soft.value[static_cast<std::size_t>(y * 300 + x)] *= static_cast<float>(1.0 - std::hypot(x - 149.5, y - 149.5) / 150.0);
    for (const auto& mask : {ring, soft, polygon(5)}) {
        for (double edge : {0.0, 0.6}) {
            const auto shape = make_iris_shape(iris_polar(mask), 0.0);
            CHECK(shape.reach > 1.0 && shape.reach <= kIrisShapeMaxReach);
            IrisSettings s;
            s.image_reach = shape.reach;
            s.edge = edge;
            const auto p = plan_of(s, 150.0);
            CHECK(p.enabled);
            double sum = 0.0;
            for (int y = -p.extent; y <= p.extent; ++y)
                for (int x = -p.extent; x <= p.extent; ++x) {
                    if (std::hypot(x, y) < 6.0) {  // 中心の近くはシェーダと同じく 4x4 で平均
                        for (int a = 0; a < 16; ++a) sum += iris_image_kernel_at(p, shape, x + (a % 4 + 0.5) / 4 - 0.5, y + (a / 4 + 0.5) / 4 - 0.5)[1] / 16.0;
                    } else {
                        sum += iris_image_kernel_at(p, shape, x, y)[1];
                    }
                }
            CHECK(near(sum / p.energy[1], 1.0, 0.02));
        }
    }
}

TEST_CASE("iris_shape: 核は届く範囲の外で 0 (細い形も上限に収まる)") {
    const auto cross = draw(500, 500, [](double x, double y) { return std::fabs(x - 250) < 6 || std::fabs(y - 250) < 6; });
    for (const auto& mask : {cross, polygon(3), polygon(5)}) {
        const auto shape = make_iris_shape(iris_polar(mask), 0.0);
        CHECK(shape.reach <= kIrisShapeMaxReach);
        IrisSettings s;
        s.image_reach = shape.reach;
        s.edge = 0.5;
        const auto p = plan_of(s, 200.0);
        CHECK(p.enabled);
        for (int i = 0; i < 720; ++i) {
            const double th = kPi * i / 360.0;
            CHECK(iris_image_kernel_at(p, shape, std::cos(th) * p.extent, std::sin(th) * p.extent)[1] < 1e-9);
        }
    }
    CHECK(near(make_iris_shape(iris_polar(cross), 0.0).reach, kIrisShapeMaxReach, 1e-12));
}

TEST_CASE("iris_shape: 丸み 100% はどの形でも円、途中は少しずつ変わる") {
    const auto ring = draw(400, 400, [](double x, double y) {
        const double r = std::hypot(x - 200, y - 200);
        return r < 180 && r > 90;
    });
    const auto half = draw(400, 400, [](double x, double) { return x > 200; });  // 半分だけの形
    for (const auto& mask : {ring, half, polygon(3)}) {
        const auto polar = iris_polar(mask);
        const auto circle = make_iris_shape(polar, 1.0);
        CHECK(near(circle.reach, 1.0, 0.01));
        for (double turn : {0.0, 0.2, 0.55, 0.9}) {
            CHECK(near(iris_shape_at(circle, turn, 0.3).mean, 1.0, 1e-3));
            CHECK(near(iris_shape_at(circle, turn, 0.98).value, 1.0, 1e-3));
            CHECK(near(iris_shape_at(circle, turn, 2.0).mean, 0.25, 0.01));
        }
        double last = make_iris_shape(polar, 0.0).reach;
        for (int i = 1; i <= 20; ++i) {
            const double r = make_iris_shape(polar, i / 20.0).reach;
            CHECK(std::fabs(r - last) < 0.2);
            last = r;
        }
    }
}

TEST_CASE("iris_shape: 向き (画像の右 = 角度 0、下 = 1/4 回転) と、重心が中心になること") {
    // 左右の非対称な形: 右向きの三角 (底辺が左)
    const auto tri = draw(300, 200, [](double x, double y) { return in_polygon(y - 90, -(x - 100), 3, 80); });
    const auto s = make_iris_shape(iris_polar(tri), 0.0);
    CHECK(near(s.reach, iris_circumradius(3, 0.0), 0.03));
    CHECK(iris_shape_at(s, 0.0, 0.9).value > 0.9);    // 右の角
    CHECK(iris_shape_at(s, 0.5, 0.6).value < 0.1);    // 左は底辺まで (半径の半分)
    CHECK(near(iris_shape_at(s, 0.25, 0.4).value, iris_shape_at(s, 0.75, 0.4).value, 0.05));
    const auto down = draw(200, 200, [](double x, double y) { return in_polygon(x - 100, -(y - 100), 3, 80); });
    CHECK(iris_shape_at(make_iris_shape(iris_polar(down), 0.0), 0.25, 0.9).value > 0.9);  // 下の角
}

TEST_CASE("iris_shape: 画像から形を取り出す (透過・白地に黒・黒地に白・白地に赤)") {
    auto in = [](int x, int y) { return std::hypot(x - 60.0, y - 40.0) < 25.0; };
    using C = std::array<float, 4>;
    const C clear{0, 0, 0, 0}, white{1, 1, 1, 1}, black{0, 0, 0, 1}, red{1, 0, 0, 1};
    for (const auto& [on, off] : {std::pair{white, clear}, {black, clear}, {black, white}, {white, black}, {red, white}, {C{0.3f, 0.3f, 0.3f, 0.5f}, clear}}) {
        const auto m = from_image(120, 90, [&](int x, int y) { return in(x, y) ? on : off; });
        CHECK(!m.empty());
        double sum = 0.0;
        for (float v : m.value) sum += v;
        CHECK(near(sum, kPi * 25 * 25, 30.0));
    }
    // JPEG のような背景のむらは形に入れない
    const auto noisy = from_image(120, 90, [&](int x, int y) {
        const float n = 0.03f * static_cast<float>((x * 7 + y * 13) % 5) / 4.0f;
        return in(x, y) ? C{n, n, n, 1} : C{1 - n, 1 - n, 1 - n, 1};
    });
    CHECK(noisy.value[0] == 0.0f);
    CHECK(noisy.value[119] == 0.0f);
    // 形の無い画像
    CHECK(from_image(50, 50, [&](int, int) { return clear; }).empty());
    CHECK(from_image(50, 50, [&](int, int) { return white; }).empty());
    CHECK(iris_mask_from_image(0, 0, [](int, float*) {}).empty());
    CHECK(iris_polar(IrisMask{}).empty());
    CHECK(make_iris_shape(IrisPolar{}, 0.0).empty());
    CHECK(from_image(1, 1, [&](int, int) { return white; }).empty());
}

TEST_CASE("iris_shape: 大きい画像の中の小さい形も細かく読む") {
    const auto m = from_image(4000, 3000, [](int x, int y) {
        return in_polygon(x - 3000.0, y - 700.0, 5, 150) ? std::array<float, 4>{1, 1, 1, 1} : std::array<float, 4>{0, 0, 0, 0};
    });
    CHECK(!m.empty());
    CHECK(m.width >= 250 && m.width <= kIrisMaskSize);
    const auto s = make_iris_shape(iris_polar(m), 0.0);
    CHECK(near(s.reach, iris_circumradius(5, 0.0), 0.03));
}

TEST_CASE("iris_shape: 形の取り方 (1.9.0)。明るさは輝度の濃淡、不透明度は色によらない形") {
    using C = std::array<float, 4>;
    // 左半分が明るく (リニアで 1)、右半分が暗い (リニアで約 0.21) 円。周りは透明
    const auto color = [](int x, int y) {
        if (std::hypot(x + 0.5 - 60.0, y + 0.5 - 60.0) >= 40.0) return C{0, 0, 0, 0};
        const float v = x < 60 ? 1.0f : 0.5f;
        return C{v, v, v, 1};
    };
    const auto get = [&](IrisMaskSource source) {
        return iris_mask_from_image(120, 120, [&](int y, float* row) {
            for (int x = 0; x < 120; ++x) {
                const C c = color(x, y);
                std::copy(c.begin(), c.end(), row + x * 4);
            }
        }, source);
    };
    const auto at = [](const IrisMask& m, int x, int y) { return static_cast<double>(m.value[static_cast<std::size_t>(y * m.width + x)]); };
    const auto a = get(IrisMaskSource::Auto), l = get(IrisMaskSource::Brightness), t = get(IrisMaskSource::Alpha);
    CHECK(a.value == t.value);  // 透けている所がある画像の「自動」は不透明度
    CHECK(near(at(t, 40, 60), 1.0, 1e-6) && near(at(t, 80, 60), 1.0, 1e-6));
    CHECK(near(at(l, 40, 60), 1.0, 1e-4) && near(at(l, 80, 60), 0.214, 1e-3));
    CHECK(at(l, 5, 5) == 0.0 && at(t, 5, 5) == 0.0);
    // 明るさは、いちばん明るい所を 1 にする (暗い灰色だけの形も、同じ大きさの形になる)
    const auto dim = iris_mask_from_image(50, 50, [](int y, float* row) {
        for (int x = 0; x < 50; ++x)
            for (int k = 0; k < 4; ++k) row[x * 4 + k] = k == 3 ? 1.0f : (x > 10 && x < 40 && y > 10 && y < 40 ? 0.2f : 0.0f);
    }, IrisMaskSource::Brightness);
    CHECK(!dim.empty() && near(at(dim, 25, 25), 1.0, 1e-6) && at(dim, 5, 5) == 0.0);
    // 真っ黒な画像の「明るさ」、完全に透明な画像の「不透明度」からは形を取り出せない
    const auto flat = [](float rgb, float alpha, IrisMaskSource source) {
        return iris_mask_from_image(20, 20, [=](int, float* row) {
            for (int x = 0; x < 20; ++x)
                for (int k = 0; k < 4; ++k) row[x * 4 + k] = k == 3 ? alpha : rgb;
        }, source);
    };
    CHECK(flat(0.0f, 1.0f, IrisMaskSource::Brightness).empty());
    CHECK(flat(0.0f, 0.0f, IrisMaskSource::Alpha).empty());
    // 全体が同じ不透明の画像も「不透明度」なら四角い形になる (レイヤーの図形の四角など)
    CHECK(!flat(1.0f, 1.0f, IrisMaskSource::Alpha).empty());
    CHECK(flat(1.0f, 1.0f, IrisMaskSource::Auto).empty());
}

TEST_CASE("iris_shape: レイヤーに置いた四角形の図形 (全体が同じ色で不透明) は、四角の形になる (1.9.0)") {
    const auto mask = [](float rgb, float alpha, bool plain_is_shape) {
        const auto read = [=](const PixelRect& area, int f, IrisCells& out) {
            const Size n = iris_cell_size(area, f);
            out.width = n.width;
            out.height = n.height;
            out.rgba.assign(static_cast<std::size_t>(n.width * n.height), {rgb, rgb, rgb, alpha});
            return true;
        };
        return iris_mask(300, 200, read, IrisMaskSource::Auto, plain_is_shape);
    };
    CHECK(mask(0.7f, 1.0f, false).empty());  // 画像ファイルでは、今までどおり「形が無い」
    const IrisMask m = mask(0.7f, 1.0f, true);
    CHECK(m.width == 300 && m.height == 200);
    CHECK(std::all_of(m.value.begin(), m.value.end(), [](float v) { return v == 1.0f; }));
    CHECK(mask(0.0f, 0.0f, true).empty());  // 何も描かれていないレイヤーは、形が無い
}

TEST_CASE("iris_shape: 縮めるのを GPU に任せるもの (1.9.0) は、画像から直接作るものと同じ形") {
    // 1500 x 900 の画像 (縮める率 3)。小さい形なので、周りだけをもう 1 度読む
    const auto inside = [](int x, int y) { return in_polygon(x + 0.5 - 1000, y + 0.5 - 300, 6, 90); };
    int calls = 0;
    const auto read = [&](const PixelRect& area, int f, IrisCells& out) {
        ++calls;
        CHECK(f == iris_cell_scale(area.x1 - area.x0, area.y1 - area.y0));
        const Size size = iris_cell_size(area, f);
        out.width = size.width;
        out.height = size.height;
        CHECK(size.width <= kIrisMaskSize && size.height <= kIrisMaskSize);
        out.rgba.assign(static_cast<std::size_t>(size.width * size.height), {});
        for (int cy = 0; cy < size.height; ++cy)
            for (int cx = 0; cx < size.width; ++cx) {
                float sum = 0.0f;
                int n = 0;
                for (int y = area.y0 + cy * f; y < std::min(area.y0 + (cy + 1) * f, area.y1); ++y)
                    for (int x = area.x0 + cx * f; x < std::min(area.x0 + (cx + 1) * f, area.x1); ++x, ++n) sum += inside(x, y) ? 1.0f : 0.0f;
                const float v = sum / static_cast<float>(n);
                out.rgba[static_cast<std::size_t>(cy * size.width + cx)] = {v, v, v, v};
            }
        return true;
    };
    const auto gpu = make_iris_shape(iris_polar(iris_mask(1500, 900, read, IrisMaskSource::Auto)), 0.0);
    CHECK(calls == 2);
    const auto cpu = make_iris_shape(iris_polar(from_image(1500, 900, [&](int x, int y) {
        return inside(x, y) ? std::array<float, 4>{1, 1, 1, 1} : std::array<float, 4>{0, 0, 0, 0};
    })), 0.0);
    CHECK(near(gpu.reach, cpu.reach, 0.01));
    CHECK(near(gpu.reach, iris_circumradius(6, 0.0), 0.03));
    for (double turn : {0.0, 0.13, 0.5, 0.8})
        for (double v : {0.2, 0.7, 0.95}) CHECK(near(iris_shape_at(gpu, turn, v).mean, iris_shape_at(cpu, turn, v).mean, 0.03));
    // 読めなかったとき
    CHECK(iris_mask(100, 100, [](const PixelRect&, int, IrisCells&) { return false; }, IrisMaskSource::Auto).empty());
}
