#include <cmath>

#include "deepglow/mask.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

namespace {
bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
}  // namespace

TEST_CASE("mask: 中央に置くと、キャンバス中心 = マスク中心") {
    const auto m = make_mask_map({700, 500}, {300, 100}, {});
    double u = 0, v = 0;
    mask_uv(m, 350.0, 250.0, u, v);
    CHECK(near(u, 0.5) && near(v, 0.5));
    mask_uv(m, 200.0, 200.0, u, v);  // マスクの左上の角
    CHECK(near(u, 0.0) && near(v, 0.0));
    mask_uv(m, 500.0, 300.0, u, v);  // 右下の角
    CHECK(near(u, 1.0) && near(v, 1.0));
}

TEST_CASE("mask: ずらす・拡大・回転") {
    MaskPlacement p;
    p.offset_x = 100.0;
    p.scale_x = p.scale_y = 2.0;
    auto m = make_mask_map({700, 500}, {100, 100}, p);
    double u = 0, v = 0;
    mask_uv(m, 450.0, 250.0, u, v);  // 置いた中心
    CHECK(near(u, 0.5) && near(v, 0.5));
    mask_uv(m, 550.0, 350.0, u, v);  // 2 倍なので 100px 先がマスクの角
    CHECK(near(u, 1.0) && near(v, 1.0));
    // 90 度回すと、マスクの右 (u=1) がキャンバスの下に来る (y 下向き・時計回り)
    p = {};
    p.rot_deg = 90.0;
    m = make_mask_map({700, 500}, {100, 100}, p);
    mask_uv(m, 350.0, 300.0, u, v);
    CHECK(near(u, 1.0) && near(v, 0.5));
}

TEST_CASE("mask: レイヤーの位置 — フィルタオブジェクト (自分 = 画面) なら位置そのまま") {
    ObjectPose screen, mask;
    mask.x = 120.0;
    mask.y = -40.0;
    mask.sx = mask.sy = 0.5;
    mask.rz = 30.0;
    const auto p = relative_placement(screen, mask);
    CHECK(near(p.offset_x, 120.0) && near(p.offset_y, -40.0));
    CHECK(near(p.scale_x, 0.5) && near(p.rot_deg, 30.0));
}

TEST_CASE("mask: レイヤーの位置 — 自分が拡大・回転していれば、自分の画像の向きと大きさで見る") {
    ObjectPose self, mask;
    self.x = 100.0;
    self.sx = self.sy = 2.0;
    self.rz = 90.0;
    mask.x = 100.0;
    mask.y = 200.0;  // 自分の真下 200px
    mask.sx = mask.sy = 2.0;
    mask.rz = 90.0;
    const auto p = relative_placement(self, mask);
    // 自分は 90 度回っているので、画面の「下」は自分の画像の「右」。2 倍なので 100px
    CHECK(near(p.offset_x, 100.0) && near(p.offset_y, 0.0));
    CHECK(near(p.scale_x, 1.0) && near(p.rot_deg, 0.0));
}

TEST_CASE("mask: 拡大率 0 や不正な値でも割らない") {
    MaskPlacement p;
    p.scale_x = 0.0;
    p.scale_y = NAN;
    const auto m = make_mask_map({100, 100}, {10, 10}, p);
    CHECK(std::isfinite(m.m[0]) && std::isfinite(m.m[3]));
    const auto z = make_mask_map({100, 100}, {0, 0}, {});
    CHECK(z.s[0] == 0.0f);
}

TEST_CASE("mask: 画像を覆うように置くと、キャンバスの短い方向にぴったり、長い方向ははみ出す") {
    // キャンバス 1920x1080、画像 1000x1000 → 1.92 倍 (横にぴったり、縦ははみ出す)
    const auto p = fit_placement({1920, 1080}, {1000, 1000}, ImageFit::Cover, 1.0);
    CHECK(near(p.scale_x, 1.92) && near(p.scale_y, 1.92));
    const auto m = make_mask_map({1920, 1080}, {1000, 1000}, p);
    double u = 0, v = 0;
    mask_uv(m, 0.0, 540.0, u, v);
    CHECK(near(u, 0.0) && near(v, 0.5));
    mask_uv(m, 1920.0, 0.0, u, v);
    CHECK(near(u, 1.0) && v > 0.0);  // 上端は画像の途中 (はみ出た所が切れる)
}

TEST_CASE("mask: 中央に等倍 + 拡大率") {
    const auto p = fit_placement({1920, 1080}, {100, 50}, ImageFit::Center, 2.0);
    CHECK(near(p.scale_x, 2.0) && near(p.offset_x, 0.0));
    const auto q = fit_placement({1920, 1080}, {100, 50}, ImageFit::Cover, NAN);
    CHECK(near(q.scale_x, 21.6));  // 1080 / 50
}
