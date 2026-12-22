// 絞りの形を画像から作る (1.8.0) のテスト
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
