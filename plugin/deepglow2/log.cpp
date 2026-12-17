#include "log.hpp"

#include <cstdarg>
#include <cwchar>

namespace deepglow::win {
namespace {

LOG_HANDLE* g_logger = nullptr;

void emit(void (*fn)(LOG_HANDLE*, LPCWSTR), const wchar_t* fmt, va_list args) {
    if (!g_logger || !fn) return;
    wchar_t buf[1024];
    std::vswprintf(buf, sizeof(buf) / sizeof(buf[0]), fmt, args);
    fn(g_logger, buf);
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
