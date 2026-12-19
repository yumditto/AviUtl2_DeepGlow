#pragma once
// 自作プリセット (1.6.0) のファイルの読み書き (Windows)。書式は core の user_preset
#include <string>

namespace deepglow::win {

// ドキュメント\Lumina Glow\プリセット (無ければ作る)。作れなければ空
std::wstring user_preset_folder();
// ファイルを丸ごと読む (8 MB まで)。読めなければ false
bool read_whole_file(const std::wstring& path, std::string& out);
// 新しいファイルとして書く (同じ名前があれば失敗)。書けなければ false
bool write_new_file(const std::wstring& path, const std::string& data);
bool file_exists(const std::wstring& path);
// 今の日時 (ローカル)
void local_time(int& year, int& month, int& day, int& hour, int& minute, int& second);

}  // namespace deepglow::win
