#pragma once
// ファイルの読み書きと、保存の窓 (Windows)。自作プリセット (1.6.0〜) と画像の形の絞り (1.8.0) で使う。プリセットの書式は core の user_preset
#include <windows.h>

#include <cstdint>
#include <string>

namespace deepglow::win {

// ドキュメント\LuminousGlow\プリセット (無ければ作る)。作れなければ空
std::wstring user_preset_folder();
// ファイルを丸ごと読む (8 MB まで)。読めなければ false
bool read_whole_file(const std::wstring& path, std::string& out);
// ファイルに書く (あれば上書き)。書けなければ false で、前のファイルは残る (隣に書いてから置き換える。1.8.2)
bool write_whole_file(const std::wstring& path, const std::string& data);
// ファイルの更新日時と大きさ (中身が変わったかの目印)。取れなければ false (0 のまま)
bool file_stamp(const std::wstring& path, std::uint64_t& time, std::uint64_t& size);
// 今の日時 (ローカル)
void local_time(int& year, int& month, int& day, int& hour, int& minute, int& second);

// 「名前を付けて保存」の窓 (Windows の標準のもの)。initial_dir に default_name を入れて出す。
// 選んだら path に入れて true。キャンセル・失敗は false (失敗のときは error に理由)
bool ask_save_path(HWND owner, const std::wstring& initial_dir, const std::wstring& default_name, std::wstring& path,
                   std::wstring& error);

// fn を、今の処理 (ボタンの呼び出し = 本体の編集の最中) が終わったあとに、同じ (メイン) スレッドで呼ぶ。
// 窓を出すのは本体の編集の最中を避ける (本体が固まらないように)。まだ呼ばれていない fn があれば置き換える
bool run_after_current(void (*fn)());
// まだ呼ばれていない fn を取り消す (プラグインの終了時。1.8.2)
void cancel_after_current();

}  // namespace deepglow::win
