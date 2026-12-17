// 依存なしの小さなテストランナー。CHECK が 1 つでも落ちたら終了コード 1
#include <cstdio>

#include "test_helpers.hpp"

namespace dgtest {
std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}
int failures = 0;
}  // namespace dgtest

int main() {
    for (const auto& c : dgtest::registry()) {
        const int before = dgtest::failures;
        c.fn();
        std::printf("%s %s\n", dgtest::failures == before ? "[ OK ]" : "[FAIL]", c.name);
    }
    std::printf("%zu tests, %d failed checks\n", dgtest::registry().size(), dgtest::failures);
    return dgtest::failures == 0 ? 0 : 1;
}
