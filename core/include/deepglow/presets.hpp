#pragma once
// プリセット・初期値に戻す (S9) の中身と、本体の「設定項目の値を文字列で書く」機能に渡す値の書き方。
// 書き方は本体の版で違うことがあるので、今の値の書き方 (小数の桁数・16 進の前置き・大文字小文字) に合わせる
#include <string>
#include <vector>

namespace deepglow {

struct PresetValue {
    const wchar_t* key;    // 設定名 (保存に使われる名前。例: L"光条::本数")
    const wchar_t* value;  // 値 (トラックバー: 数, チェック: 0/1, 色: 6 桁の 16 進, 選択: 選択肢の名前)
};

struct Preset {
    const wchar_t* name;
    std::vector<PresetValue> values;
};

// 「種類」の並び (0 = 標準)
const std::vector<Preset>& presets();
// プリセットを適用するとき、先に初期値に戻すグループと項目
const std::vector<const wchar_t*>& preset_reset_groups();
const std::vector<const wchar_t*>& preset_reset_items();

// 値の書き方
bool parse_number(const std::string& s, double& out);   // 前後の空白は許す
int decimals_of(const std::string& s);                   // 小数点以下の桁数 (数でなければ -1)
int decimals_for_step(double step);                      // 1 → 0, 0.1 → 1, 0.01 → 2 ...
std::string format_fixed(double v, int decimals);        // "-0" は "0" にする
// 今の値 current の書き方に合わせた数 (current が数でなければ step から桁数を決める)
std::string format_track(double v, const std::string& current, double step);
// 色 (0xRRGGBB) を current の書き方 (前置き "0x" / "#"・桁数・大文字) に合わせる。current が空なら "rrggbb"
std::string format_color(unsigned rgb, const std::string& current);
bool parse_color(const std::string& s, unsigned& rgb);   // "ffffff" / "0xffffff" / "#ffffff" / 10 進

// 本体へ書く値の候補 (1.4.0 と同じ書き方)。1 つ目が本命で、今の値 current と同じ文字列なら書かない。
// 2 つ目は 1 つ目が書けなかったときの代わり (1 つ目と同じなら付けない)
// トラックバー: current に小数点があればその後の数字の桁数 (9 まで)、無ければ step の桁数。代わりは末尾の 0 を落とした形
std::vector<std::string> track_candidates(double v, double step, const std::string& current);
// チェック: current が "true" / "false" なら語で、それ以外は 0 / 1 で。代わりはもう一方
std::vector<std::string> check_candidates(bool on, const std::string& current);
// 色: 6 桁の 16 進。current に A〜F の大文字があれば大文字。current がちょうど 8 桁の 16 進なら末尾 2 桁 (α) を残し、代わりは 6 桁
std::vector<std::string> color_candidates(unsigned rgb, const std::string& current);
// 選択: current が整数 (符号付き可) なら値の数で、それ以外は名前 (UTF-8) で。代わりはもう一方
std::vector<std::string> select_candidates(int value, const std::string& name, const std::string& current);

std::string to_utf8(const std::wstring& w);
std::wstring from_utf8(const std::string& s);

}  // namespace deepglow
