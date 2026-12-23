#include "log.hpp"

#include <algorithm>
#include <cstdarg>
#include <cwchar>
#include <new>

namespace deepglow::win {
namespace {

LOG_HANDLE* g_logger = nullptr;

constexpr std::size_t kLine = 1000;    // 本体のログの 1 行 (1024 文字まで) に入れる長さ
constexpr std::size_t kLong = 32768;   // これより長い文は切る

// 本体の 1 行に収まらない文は、行を分けて全部出す (1.8.2。前は 1023 文字で切れて、書けなかった項目の一覧などが途中で消えた)
void emit(void (*fn)(LOG_HANDLE*, LPCWSTR), const wchar_t* fmt, va_list args) noexcept {
    if (!g_logger || !fn) return;
    wchar_t line[kLine + 1];
    va_list again;
    va_copy(again, args);
    const int n = std::vswprintf(line, kLine + 1, fmt, args);
    wchar_t* text = nullptr;
    if (n < 0 || static_cast<std::size_t>(n) > kLine) {
        text = new (std::nothrow) wchar_t[kLong];
        if (text) {
            text[0] = L'\0';
            std::vswprintf(text, kLong, fmt, again);
            text[kLong - 1] = L'\0';
        }
    }
    va_end(again);
    if (!text) {
        line[kLine] = L'\0';
        fn(g_logger, line);
        return;
    }
    const std::size_t len = std::wcslen(text);
    for (std::size_t pos = 0; pos < len;) {
        std::size_t k = std::min(kLine, len - pos);
        // サロゲートペアの途中では分けない
        if (pos + k < len && k > 1 && text[pos + k - 1] >= 0xD800 && text[pos + k - 1] <= 0xDBFF) --k;
        std::wmemcpy(line, text + pos, k);
        line[k] = L'\0';
        fn(g_logger, line);
        pos += k;
    }
    delete[] text;
}

}  // namespace

void set_logger(LOG_HANDLE* logger) { g_logger = logger; }

void log_info(const wchar_t* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    emit(g_logger ? g_logger->info : nullptr, fmt, a);
    va_end(a);
}

void log_warn(const wchar_t* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    emit(g_logger ? g_logger->warn : nullptr, fmt, a);
    va_end(a);
}

void log_error(const wchar_t* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    emit(g_logger ? g_logger->error : nullptr, fmt, a);
    va_end(a);
}

}  // namespace deepglow::win
