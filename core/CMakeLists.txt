# 環境に依存しない計算 (Windows / SDK ヘッダを include しない)。Linux でもテストできるようにする
add_library(deepglow_core STATIC
  src/plan.cpp
  src/half.cpp
  src/glow_plan.cpp
  src/margin.cpp
  src/mask.cpp
  src/color.cpp
  src/color_space.cpp
  src/effects.cpp
  src/presets.cpp
  src/pool_policy.cpp
  src/iris.cpp
  src/iris_shape.cpp
  src/user_preset.cpp
)
add_library(deepglow::core ALIAS deepglow_core)
target_include_directories(deepglow_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
deepglow_configure_target(deepglow_core)
