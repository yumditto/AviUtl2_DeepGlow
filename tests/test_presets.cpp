#include <set>
#include <string>
#include <vector>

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
    CHECK(preset_reset_items().size() == 6);
}

TEST_CASE("presets: 名前は元の意味のカタカナ英語 (1.4.7)。選択肢の値 0〜10 の並びは 1.4.0 と同じ") {
    const std::vector<std::wstring> expect = {L"スタンダード", L"ソフトグロー",   L"ネオン",     L"ハイライト",
                                              L"フレイム",     L"アナモルフィック", L"ドリーム",   L"クロマティック",
                                              L"シネマ",       L"スターバースト",   L"ゴッドレイ"};
    const auto& p = presets();
    CHECK(p.size() == expect.size());
    std::set<std::wstring> seen;
    for (std::size_t i = 0; i < p.size() && i < expect.size(); ++i) {
        CHECK(p[i].name == expect[i]);
        CHECK(seen.insert(p[i].name).second);
    }
    // 値は 1.4.0 と同じ (例: 3 番は しきい値 0.75、9 番は 光条 8 本)
    bool th = false, rays = false;
    for (const auto& v : p[3].values) th = th || (std::wstring(v.key) == L"しきい値" && std::wstring(v.value) == L"0.75");
    for (const auto& v : p[9].values) rays = rays || (std::wstring(v.key) == L"光条::本数" && std::wstring(v.value) == L"8 本");
    CHECK(th);
    CHECK(rays);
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

TEST_CASE("書く値の候補: 1.4.0 と同じ (疑似 GPU で 1.4.0 のボタンを押して記録した書き方)") {
    using V = std::vector<std::string>;
    // トラックバー: 今の値に小数点があればその桁数 (9 まで)、無ければ刻みの桁数。代わりは末尾の 0 を落とす
    CHECK((track_candidates(1.0, 0.001, "1") == V{"1.000", "1"}));
    CHECK((track_candidates(1.0, 0.001, "1.5") == V{"1.0", "1"}));
    CHECK((track_candidates(1.0, 0.001, "1.0004") == V{"1.0000", "1"}));
    CHECK((track_candidates(1.0, 0.001, "1.123456789012") == V{"1.000000000", "1"}));
    CHECK((track_candidates(1.0, 0.001, "1.") == V{"1"}));
    CHECK((track_candidates(1.0, 0.001, "1.5e3") == V{"1.0", "1"}));
    CHECK((track_candidates(1.0, 0.001, "") == V{"1.000", "1"}));
    CHECK((track_candidates(0.35, 0.001, "0.5") == V{"0.3", "0.35"}));
    CHECK((track_candidates(1.9, 0.01, "3.0") == V{"1.9"}));
    CHECK((track_candidates(0.0, 0.01, "-1") == V{"0.00", "0"}));
    // チェック
    CHECK((check_candidates(false, "true") == V{"false", "0"}));
    CHECK((check_candidates(false, "1") == V{"0", "false"}));
    CHECK((check_candidates(true, "0.0") == V{"1", "true"}));
    // 色
    CHECK((color_candidates(0xff9a3c, "ffffff") == V{"ff9a3c"}));
    CHECK((color_candidates(0xff9a3c, "#FFFFFF") == V{"FF9A3C"}));
    CHECK((color_candidates(0xff9a3c, "0X123456") == V{"ff9a3c"}));
    CHECK((color_candidates(0xff9a3c, "FFFFFF80") == V{"FF9A3C80", "FF9A3C"}));
    CHECK((color_candidates(0xff9a3c, "16751164") == V{"ff9a3c64", "ff9a3c"}));
    CHECK((color_candidates(0xff9a3c, "#ffffff80") == V{"ff9a3c"}));
    // 選択
    CHECK((select_candidates(0, "なし", "1") == V{"0", "なし"}));
    CHECK((select_candidates(0, "なし", "-1") == V{"0", "なし"}));
    CHECK((select_candidates(0, "なし", "00") == V{"0", "なし"}));
    CHECK((select_candidates(0, "なし", " 0") == V{"なし", "0"}));
    CHECK((select_candidates(0, "なし", "0.0") == V{"なし", "0"}));
    CHECK((select_candidates(0, "なし", "") == V{"なし", "0"}));
}

TEST_CASE("UTF-8 との変換") {
    const std::wstring w = L"光条::本数 8 本";
    CHECK(from_utf8(to_utf8(w)) == w);
    CHECK(to_utf8(L"A") == "A");
}
