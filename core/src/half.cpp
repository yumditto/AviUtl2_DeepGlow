#include "deepglow/half.hpp"

#include <cmath>
#include <limits>

namespace deepglow {

float half_to_float(std::uint16_t h) {
    const int sign = (h >> 15) & 1;
    const int exp = (h >> 10) & 0x1f;
    const int mant = h & 0x3ff;
    float v = 0.0f;
    if (exp == 0) {
        v = std::ldexp(static_cast<float>(mant), -24);  // 0 / 非正規化数
    } else if (exp == 31) {
        v = mant ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    } else {
        v = std::ldexp(static_cast<float>(mant + 1024), exp - 25);
    }
    return sign ? -v : v;
}

}  // namespace deepglow
