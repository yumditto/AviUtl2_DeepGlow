#pragma once
// AviUtl2 SDK ヘッダを正しい順序で include するためのラッパー (3Dシーンと同じ)
// SDK ヘッダは LPCWSTR / BYTE / int64_t / std::size_t を自前で include せずに使うため、先に用意する
#include <cstddef>
#include <cstdint>

#include <windows.h>

#include "filter2.h"
#include "logger2.h"
#include "plugin2.h"  // EDIT_SECTION (ボタンのコールバック。S9)
