#pragma once
// 自作プリセット (1.6.0): 今の設定をファイルに保存し、プリセットの「カスタム (ファイル)」で読み込む。
// ファイルは UTF-8 (BOM 付き)・CRLF のテキスト。1 行目の見出しで LuminousGlow のプリセットだと分かるようにし、
// あとは「設定名=値」を 1 行ずつ。値は本体が返す文字列 (エイリアスと同じ書き方) のまま
#include <string>
#include <vector>

namespace deepglow {

struct UserPresetEntry {
    std::wstring key;   // 設定名 (保存に使われる名前。例: L"光条::本数")
    std::string value;  // 値 (UTF-8。本体の書き方のまま)
};

inline constexpr wchar_t kUserPresetExtension[] = L".lgpreset";
inline constexpr int kUserPresetValue = 100;  // プリセット::種類 の「カスタム (ファイル)」の値 (組み込みは 0〜)

// 保存するグループか (プリセット・診断のほかは全部。画像ファイルの場所・位置マスクも含む)
bool user_preset_includes_group(const std::wstring& group);

// ファイルの中身 (UTF-8 BOM・CRLF)。version は書いた版 (見出しのあとに入れるだけ)
std::string format_user_preset(const std::vector<UserPresetEntry>& entries, const std::wstring& version);
// 読む。見出しが無ければ false (LuminousGlow のプリセットではない。1.6.x の「Lumina Glow」の見出しも読む)。BOM・LF だけの改行・空行・# の行・前後の空白は許す。
// 同じ設定名が 2 回あれば後の値。= の無い行は飛ばす
bool parse_user_preset(const std::string& text, std::vector<UserPresetEntry>& out);

// 保存するファイルの名前: 「プリセット_2026-12-19_161605.lgpreset」。n が 2 以上なら「…_161605_2.lgpreset」(同じ秒に重なったとき)
std::wstring user_preset_file_name(int year, int month, int day, int hour, int minute, int second, int n = 1);

}  // namespace deepglow
