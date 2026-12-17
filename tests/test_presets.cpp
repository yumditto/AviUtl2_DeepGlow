#include <set>
#include <string>

#include "deepglow/presets.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

TEST_CASE("presets: 11 種類、1 つ目は標準で空、同じキーを 2 回書かない") {
    const auto& p = presets();
    CHECK(p.size() == 11);
    CHECK(p[0].values.empty());
    for (const auto& x : p) {
        std::set<std::wstring> keys;
        for (const auto& v : x.values) CHECK(keys.insert(v.key).second);
    }
    CHECK(preset_reset_groups().size() == 5);
    CHECK(preset_reset_items().size() == 5);
}

TEST_CASE("値の書き方: 今の値の桁数に合わせる") {
    CHECK(decimals_of("100.00") == 2);
    CHECK(decimals_of("3") == 0);
    CHECK(decimals_of("abc") == -1);
    CHECK(format_track(1.5, "100.00", 0.01) == "1.50");
    CHECK(format_track(100, "", 0.1) == "100.0");
    CHECK(format_track(-0.0001, "0.00", 0.01) == "0.00");
    CHECK(decimals_for_step(0.001) == 3);
    CHECK(decimals_for_step(1.0) == 0);
}

TEST_CASE("値の書き方: 色は前置き・桁数・大文字を合わせる") {
    CHECK(format_color(0x4a8cff, "ffffff") == "4a8cff");
    CHECK(format_color(0x4a8cff, "0xFFFFFF") == "0x4A8CFF");
    CHECK(format_color(0x4a8cff, "#ffffff") == "#4a8cff");
    CHECK(format_color(0x4a8cff, "ffffffff") == "ff4a8cff");
    unsigned c = 0;
    CHECK(parse_color("0xff9a3c", c) && c == 0xff9a3c);
    CHECK(parse_color("ff9a3c", c) && c == 0xff9a3c);
    CHECK(parse_color("#000000", c) && c == 0);
}

TEST_CASE("UTF-8 との変換") {
    const std::wstring w = L"光条::本数 8 本";
    CHECK(from_utf8(to_utf8(w)) == w);
    CHECK(to_utf8(L"A") == "A");
}
