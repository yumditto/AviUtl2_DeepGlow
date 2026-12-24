#include <cmath>

#include "deepglow/color_space.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
}  // namespace

TEST_CASE("color_space: 既定 (sRGB・入力と同じ) は変換なし、sRGB の転送関数") {
    const auto cs = make_color_space(InputSpace::Srgb, WorkSpace::SameAsInput);
    CHECK(!cs.matrix);
    CHECK(cs.transfer == 0);
    CHECK(near(cs_decode(cs, 0.5), 0.21404, 1e-4));
    CHECK(near(cs_encode(cs, cs_decode(cs, 0.7)), 0.7, 1e-9));
    CHECK(near(cs.luma_in[0], 0.2126, 1e-3) && near(cs.luma_in[1], 0.7152, 1e-3));
}

TEST_CASE("color_space: 白は白のまま (Rec.2020 / ACEScg)") {
    for (auto w : {WorkSpace::Rec2020, WorkSpace::AcesCg}) {
        const auto cs = make_color_space(InputSpace::Srgb, w);
        CHECK(cs.matrix);
        const Rgb white = cs_to_work(cs, {1, 1, 1});
        CHECK(near(white.r, 1.0, 2e-3) && near(white.g, 1.0, 2e-3) && near(white.b, 1.0, 2e-3));
        const Rgb back = cs_from_work(cs, cs_to_work(cs, {0.2, 0.5, 0.9}));
        CHECK(near(back.r, 0.2, 1e-9) && near(back.g, 0.5, 1e-9) && near(back.b, 0.9, 1e-9));
    }
}

TEST_CASE("color_space: sRGB の赤 → Rec.2020 (よく知られた値)") {
    const auto cs = make_color_space(InputSpace::Srgb, WorkSpace::Rec2020);
    const Rgb r = cs_to_work(cs, {1, 0, 0});
    CHECK(near(r.r, 0.6274, 1e-3) && near(r.g, 0.0691, 1e-3) && near(r.b, 0.0164, 1e-3));
}

TEST_CASE("color_space: 変換しない は値のまま、計算の色空間も使わない") {
    const auto cs = make_color_space(InputSpace::Raw, WorkSpace::AcesCg);
    CHECK(!cs.matrix);
    CHECK(cs.transfer == 2);
    CHECK(near(cs_decode(cs, 0.5), 0.5));
    const Rgb c = cs_color8(cs, 255, 128, 0);
    CHECK(near(c.r, 1.0) && near(c.g, 128 / 255.0) && near(c.b, 0.0));
}

TEST_CASE("color_space: Rec.709 / Rec.2020 はガンマ 2.4、P3 は sRGB の転送関数") {
    CHECK(make_color_space(InputSpace::Rec709, WorkSpace::SameAsInput).transfer == 1);
    CHECK(near(cs_decode(make_color_space(InputSpace::Rec2020, WorkSpace::SameAsInput), 0.5), std::pow(0.5, 2.4)));
    const auto p3 = make_color_space(InputSpace::DisplayP3, WorkSpace::SameAsInput);
    CHECK(p3.transfer == 0 && !p3.matrix);
    CHECK(near(p3.luma_in[1], 0.6917, 1e-3));  // P3 の G の輝度
}

TEST_CASE("color_space: ガンマを指定 (1.9.0) は、原色は sRGB のまま転送関数だけを変える") {
    for (double g : {1.0, 1.8, 2.2, 2.6}) {
        const auto cs = make_color_space(InputSpace::Gamma, WorkSpace::SameAsInput, g);
        CHECK(cs.transfer == 1 && cs.gamma == g && !cs.matrix);
        CHECK(near(cs_decode(cs, 0.5), std::pow(0.5, g), 1e-12));
        CHECK(near(cs_encode(cs, cs_decode(cs, 0.7)), 0.7, 1e-12));
        CHECK(near(cs.luma_w[1], 0.7152, 1e-3));
    }
    // 範囲の外と、おかしな値
    CHECK(make_color_space(InputSpace::Gamma, WorkSpace::SameAsInput, 0.0).gamma == kMinGamma);
    CHECK(make_color_space(InputSpace::Gamma, WorkSpace::SameAsInput, 99.0).gamma == kMaxGamma);
    CHECK(make_color_space(InputSpace::Gamma, WorkSpace::SameAsInput, std::nan("")).gamma == 2.2);
    // ほかの入力では使わない
    CHECK(make_color_space(InputSpace::Rec709, WorkSpace::SameAsInput, 1.0).gamma == 2.4);
    CHECK(make_color_space(InputSpace::Gamma, WorkSpace::AcesCg, 2.2).matrix);
}
