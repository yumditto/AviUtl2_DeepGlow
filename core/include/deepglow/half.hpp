#pragma once
// IEEE 754 半精度 (16bit float) ⇔ float。本体の画像 (R16G16B16A16_FLOAT) を CPU で読むとき (診断) に使う
#include <cstdint>

namespace deepglow {

float half_to_float(std::uint16_t h);

}  // namespace deepglow
