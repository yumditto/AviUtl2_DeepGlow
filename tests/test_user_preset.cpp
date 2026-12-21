#include <string>
#include <vector>

#include "deepglow/user_preset.hpp"
#include "test_helpers.hpp"

using namespace deepglow;

TEST_CASE("user_preset: 書いて読むと同じ (日本語の設定名・ファイルの場所・= を含む値)") {
    const std::vector<UserPresetEntry> in = {
        {L"半径", "250.0"},
        {L"グロー::種類", "絞り (アイリス)"},
        {L"光条::色", "ffcc88"},
        {L"レンズダート::画像", "C:\\Users\\a b\\写真\\dirt=1.png"},
        {L"光の元::画像", ""},
    };
    const std::string text = format_user_preset(in, L"1.6.0");
    CHECK(text.compare(0, 3, "\xEF\xBB\xBF") == 0);
    CHECK(text.find("\r\n") != std::string::npos);
    std::vector<UserPresetEntry> out;
    CHECK(parse_user_preset(text, out));
    CHECK(out.size() == in.size());
    for (std::size_t i = 0; i < in.size() && i < out.size(); ++i) {
        CHECK(out[i].key == in[i].key);
        CHECK(out[i].value == in[i].value);
    }
}

TEST_CASE("user_preset: 見出しの無いファイルは読まない。LF・空行・コメント・空白・重なりは許す") {
    std::vector<UserPresetEntry> out;
    CHECK(!parse_user_preset("", out));
    CHECK(!parse_user_preset("半径=100\n", out));
    CHECK(!parse_user_preset("[Other プリセット]\n半径=100\n", out));
    CHECK(!parse_user_preset("\x89PNG\r\n\x1a\n", out));
    CHECK(parse_user_preset("\n# memo\n[Lumina Glow プリセット]\n\n  半径 = 300.5  \n; x\nだめな行\n=1\n露出=1\n半径=10\n", out));
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        CHECK(out[0].key == L"半径");
        CHECK(out[0].value == "10");
        CHECK(out[1].key == L"露出");
        CHECK(out[1].value == "1");
    }
    // 見出しだけ (中身なし) は読めるが空
    CHECK(parse_user_preset("[LuminousGlow プリセット]\r\n", out));
    CHECK(out.empty());
    // 1.6.x (名前を変える前) の見出しも読む
    CHECK(parse_user_preset("\xEF\xBB\xBF[Lumina Glow プリセット]\r\n半径=5\r\n", out) && out.size() == 1);
}

TEST_CASE("user_preset: 改行を含む値・= を含む設定名は 1 行の形を壊さない") {
    const std::string text = format_user_preset({{L"a=b", "1"}, {L"半径", "1\r\n露出=9"}}, L"x");
    std::vector<UserPresetEntry> out;
    CHECK(parse_user_preset(text, out));
    CHECK(out.size() == 1);
    if (!out.empty()) {
        CHECK(out[0].key == L"半径");
        CHECK(out[0].value == "1  露出=9");
    }
}

TEST_CASE("user_preset: 保存するグループ・ファイル名") {
    CHECK(!user_preset_includes_group(L"プリセット"));
    CHECK(!user_preset_includes_group(L"診断"));
    for (const wchar_t* g : {L"グロー", L"入力", L"スタイル", L"画像ベースグロー", L"レンズダート", L"位置マスク", L"品質", L"出力"})
        CHECK(user_preset_includes_group(g));
    CHECK(user_preset_file_name(2026, 12, 19, 16, 5, 9) == L"プリセット_2026-12-19_160509.lgpreset");
    CHECK(user_preset_file_name(2026, 1, 2, 3, 4, 5, 3) == L"プリセット_2026-01-02_030405_3.lgpreset");
}
