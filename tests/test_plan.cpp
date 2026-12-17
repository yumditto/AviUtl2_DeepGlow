#include "deepglow/plan.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

TEST_CASE("expanded_size: 上下左右に余白を足す") {
    CHECK((expanded_size({100, 50}, 10) == Size{120, 70}));
    CHECK((expanded_size({100, 50}, 0) == Size{100, 50}));
    CHECK((expanded_size({100, 50}, -5) == Size{100, 50}));
}

TEST_CASE("clamp_margin: 広げた後が上限を超えない") {
    CHECK(clamp_margin(64, {1920, 1080}) == 64);
    CHECK(clamp_margin(10000, {1920, 1080}) == (kMaxTextureSize - 1920) / 2);
    CHECK(expanded_size({1920, 1080}, clamp_margin(10000, {1920, 1080})).width <= kMaxTextureSize);
    CHECK(clamp_margin(64, {kMaxTextureSize, 10}) == 0);
    CHECK(clamp_margin(0, {100, 100}) == 0);
    CHECK(clamp_margin(64, {0, 100}) == 0);
}

TEST_CASE("glow_margin: 半径 × 係数を切り上げ、上限で丸める") {
    CHECK(glow_margin(0.0, {100, 100}) == 0);
    CHECK(glow_margin(10.2, {100, 100}) == 11);
    CHECK(glow_margin(10.0, {100, 100}, 2.0) == 20);
    CHECK(glow_margin(1e9, {100, 100}) == (kMaxTextureSize - 100) / 2);
}

TEST_CASE("pyramid_levels: 最後の段のぼけ幅が半径に届く") {
    CHECK(pyramid_levels(0.5, {1920, 1080}) == 1);
    CHECK(pyramid_levels(2.0, {1920, 1080}) == 2);    // σ 1,2
    CHECK(pyramid_levels(100.0, {1920, 1080}) == 8);  // 2^7 = 128 >= 100
    CHECK(pyramid_levels(128.0, {1920, 1080}) == 8);
}

TEST_CASE("pyramid_levels: 小さい画像では段数を減らす") {
    // 短い辺 16px → 16,8,4,2 の 4 段まで
    CHECK(pyramid_levels(1000.0, {1920, 16}) == 4);
    CHECK(pyramid_levels(1000.0, {1, 1}) == 1);
    CHECK(pyramid_levels(1e9, {65536, 65536}) == kMaxLevels);
}

TEST_CASE("pyramid_sizes: 1/2 ずつ、端数は切り上げ") {
    const auto s = pyramid_sizes({295, 134}, 4);
    CHECK(s.size() == 4);
    CHECK((s[0] == Size{295, 134}));
    CHECK((s[1] == Size{148, 67}));
    CHECK((s[2] == Size{74, 34}));
    CHECK((s[3] == Size{37, 17}));
    const auto t = pyramid_sizes({3, 1}, 4);
    CHECK((t[1] == Size{2, 1}));
    CHECK((t[3] == Size{1, 1}));
    CHECK(pyramid_sizes({0, 10}, 3).empty());
    CHECK(pyramid_sizes({10, 10}, 100).size() == static_cast<std::size_t>(kMaxLevels));
}

TEST_CASE("dispatch_count: 切り上げ") {
    CHECK(dispatch_count(1920, 8) == 240);
    CHECK(dispatch_count(295, 8) == 37);
    CHECK(dispatch_count(0, 8) == 0);
    CHECK(dispatch_count(1, 8) == 1);
}
