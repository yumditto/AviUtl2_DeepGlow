cmake_minimum_required(VERSION 3.21)
# AviUtl2 用フィルタプラグイン「DeepGlow2」(AE の Deep Glow 2 相当のグロー)
project(deepglow2 VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 本体へ配布する DLL が VC++ 再頒布パッケージに依存しないよう、MSVC では静的ランタイムにする
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(DEEPGLOW_BUILD_TESTS "core の単体テストをビルドする" ${PROJECT_IS_TOP_LEVEL})
option(DEEPGLOW_WARNINGS_AS_ERRORS "警告をエラーとして扱う (CI用)" OFF)
if(WIN32)
  set(_deepglow_plugins_default ON)
else()
  set(_deepglow_plugins_default OFF)
endif()
option(DEEPGLOW_BUILD_PLUGINS "AviUtl2 プラグイン層をビルドする (Windows / MinGW クロスのみ)" ${_deepglow_plugins_default})

include(cmake/CompileOptions.cmake)

add_subdirectory(core)

if(DEEPGLOW_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(DEEPGLOW_BUILD_PLUGINS)
  if(NOT WIN32)
    message(FATAL_ERROR "DEEPGLOW_BUILD_PLUGINS は Windows ターゲットでのみ有効です")
  endif()
  add_subdirectory(plugin)
endif()
