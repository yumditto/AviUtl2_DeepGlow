# AviUtl2 プラグイン層 (Windows 専用)。計算は core に置き、ここは薄く保つ

set(DEEPGLOW_SDK_INCLUDE_DIR ${PROJECT_SOURCE_DIR}/third_party/aviutl2_sdk)
if(NOT EXISTS ${DEEPGLOW_SDK_INCLUDE_DIR}/filter2.h)
  message(FATAL_ERROR "AviUtl2 SDK ヘッダが見つかりません: ${DEEPGLOW_SDK_INCLUDE_DIR}")
endif()

add_library(aviutl2_sdk INTERFACE)
target_include_directories(aviutl2_sdk SYSTEM INTERFACE ${DEEPGLOW_SDK_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_compile_definitions(aviutl2_sdk INTERFACE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# シェーダ (.hlsl) は実行時に D3DCompile でコンパイルする (3Dシーンと同じ方式)。
# ソースを C++ の文字列として埋め込むヘッダを構成時に作る (.hlsl を変えたら再構成される)。
# 文法は CI の Windows ジョブで fxc にかけて確かめる (.github/workflows/ci.yml)
set(_shaders glow iris)
set(_shader_header ${CMAKE_CURRENT_BINARY_DIR}/generated/deepglow_shaders.hpp)
set(_content "#pragma once\n// 自動生成 (plugin/CMakeLists.txt)。編集しないこと\nnamespace deepglow::win::shaders {\n")
foreach(_name IN LISTS _shaders)
  set(_src ${CMAKE_CURRENT_SOURCE_DIR}/deepglow2/shaders/${_name}.hlsl)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_src})
  file(READ ${_src} _hlsl)
  # MSVC は 1 つの文字列リテラルを 16380 バイトまでしか扱えない (C2026) ので、行の境目で 12000 バイト以下に
  # 分けて、隣り合うリテラル (コンパイラがつなぐ) として書く。合計は 65535 バイトまで (3Dシーンと同じ)
  string(APPEND _content "inline constexpr char k_${_name}[] =\n")
  while(TRUE)
    string(LENGTH "${_hlsl}" _len)
    if(_len LESS_EQUAL 12000)
      string(APPEND _content "    R\"HLSL(${_hlsl})HLSL\";\n")
      break()
    endif()
    string(SUBSTRING "${_hlsl}" 0 12000 _head)
    string(FIND "${_head}" "\n" _cut REVERSE)
    if(_cut LESS 0)
      message(FATAL_ERROR "${_src}: 12000 バイトの中に改行がない")
    endif()
    math(EXPR _cut "${_cut} + 1")
    string(SUBSTRING "${_hlsl}" 0 ${_cut} _head)
    string(SUBSTRING "${_hlsl}" ${_cut} -1 _hlsl)
    string(APPEND _content "    R\"HLSL(${_head})HLSL\"\n")
  endwhile()
endforeach()
string(APPEND _content "}  // namespace deepglow::win::shaders\n")
file(CONFIGURE OUTPUT ${_shader_header} CONTENT "${_content}" @ONLY)

set(_plugin_sources
  deepglow2/plugin_main.cpp
  deepglow2/log.cpp
  deepglow2/user_files.cpp
  deepglow2/iris_image.cpp
  deepglow2/gpu/d3d_common.cpp
  deepglow2/gpu/state_guard.cpp
  deepglow2/gpu/texture_pool.cpp
  deepglow2/gpu/gpu_timer.cpp
  deepglow2/gpu/pipeline.cpp
)
# 通常版 (LuminousGlow.auf2) と、ボタン・プリセットを外した版 (LuminousGlow_NoButtons.auf2。S9)。1.7.0 で Lumina Glow から名前を変えた
function(deepglow_plugin target output)
  add_library(${target} SHARED ${_plugin_sources})
  set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME "${output}" SUFFIX ".auf2")
  target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated ${CMAKE_CURRENT_SOURCE_DIR}/deepglow2)
  # d3dcompiler_47.dll は Windows 10 以降に標準で入っている
  target_link_libraries(${target} PRIVATE aviutl2_sdk deepglow::core d3d11 d3dcompiler shell32 ole32 comdlg32 user32)
  deepglow_configure_target(${target})
  if(MINGW)
    # MinGW ランタイム DLL に依存しないよう静的リンク
    target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++ -s)
  endif()
endfunction()
deepglow_plugin(deepglow2 LuminousGlow)
deepglow_plugin(deepglow2_nobuttons LuminousGlow_NoButtons)
target_compile_definitions(deepglow2_nobuttons PRIVATE DEEPGLOW_NO_BUTTONS)
# 確認用 (1.8.0): 1 つの項目に非表示の条件を 2 つ付けた版。実機で起動できれば、次の版で通常版にも入れる
deepglow_plugin(deepglow2_hidetest LuminousGlow_HideTest)
target_compile_definitions(deepglow2_hidetest PRIVATE DEEPGLOW_HIDE_TEST)
if(MINGW)
  # ボタンなし版は std::string を直接使わないので、リンカが文字列の関数を libstdc++ の sstream (ロケール一式) から
  # 拾い、ファイルが 1.2 MB に膨らむ。先に文字列の部品 (string-inst) を拾わせて、1.4.0 と同じ 0.5 MB 前後にする
  target_link_options(deepglow2_nobuttons PRIVATE "-Wl,-u,_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE15_M_replace_coldEPcyPKcyy")
endif()

# 本体の代わりにプラグインを読み込み、設定一覧 (items) をたどって検査する確認用プログラム (CI の Windows ジョブで実行)
add_executable(deepglow_host_check ${PROJECT_SOURCE_DIR}/tools/host_check/host_check.cpp)
target_link_libraries(deepglow_host_check PRIVATE aviutl2_sdk)
if(MSVC)
  target_compile_options(deepglow_host_check PRIVATE /utf-8)
else()
  target_link_options(deepglow_host_check PRIVATE -municode -static)
endif()
