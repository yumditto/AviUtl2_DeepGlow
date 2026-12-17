#include <cmath>

#include "deepglow/half.hpp"
#include "test_helpers.hpp"

using deepglow::half_to_float;

TEST_CASE("half_to_float: 代表値") {
    CHECK(half_to_float(0x0000) == 0.0f);
    CHECK(half_to_float(0x3C00) == 1.0f);
    CHECK(half_to_float(0x3800) == 0.5f);
    CHECK(half_to_float(0xC000) == -2.0f);
    CHECK(half_to_float(0x7BFF) == 65504.0f);
    CHECK(half_to_float(0x0001) == std::ldexp(1.0f, -24));
    CHECK(std::isinf(half_to_float(0x7C00)));
    CHECK(std::isnan(half_to_float(0x7E00)));
    // 0.21586 (sRGB 128 をリニアにした値) 付近
    CHECK(std::fabs(half_to_float(0x32E8) - 0.2158f) < 0.001f);
}
