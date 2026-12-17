#pragma once
// 本体のログ出力 (logger2.h) への薄い窓口。本体のログは 1 行 1024 文字まで
#include "aviutl2_sdk.hpp"

namespace deepglow::win {

void set_logger(LOG_HANDLE* logger);
void log_info(const wchar_t* fmt, ...);
void log_warn(const wchar_t* fmt, ...);
void log_error(const wchar_t* fmt, ...);

}  // namespace deepglow::win
