#pragma once
#include <cstdio>
#include <vector>

namespace dgtest {
struct Case {
    const char* name;
    void (*fn)();
};
std::vector<Case>& registry();
extern int failures;
struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};
}  // namespace dgtest

#define DG_CAT2(a, b) a##b
#define DG_CAT(a, b) DG_CAT2(a, b)
#define TEST_CASE(name)                                                     \
    static void DG_CAT(dg_test_, __LINE__)();                               \
    static dgtest::Registrar DG_CAT(dg_reg_, __LINE__)(name, &DG_CAT(dg_test_, __LINE__)); \
    static void DG_CAT(dg_test_, __LINE__)()

#define CHECK(expr)                                                              \
    do {                                                                         \
        if (!(expr)) {                                                           \
            std::printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr); \
            ++dgtest::failures;                                                  \
        }                                                                        \
    } while (0)
