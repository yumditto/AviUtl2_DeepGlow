#include "user_files.hpp"

#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>

#include <algorithm>
#include <vector>

namespace deepglow::win {

namespace {
// FOLDERID_Documents (knownfolders.h と同じ値。GUID の実体をどのライブラリから取るかがコンパイラで違うので自分で持つ)
const GUID kFolderDocuments = {0xFDD39AD0, 0x238F, 0x46AF, {0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7}};
}  // namespace

std::wstring user_preset_folder() {
    PWSTR docs = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(kFolderDocuments, 0, nullptr, &docs)) && docs) base = docs;
    if (docs) CoTaskMemFree(docs);
    if (base.empty()) return L"";
    const std::wstring app = base + L"\\LuminousGlow";
    const std::wstring dir = app + L"\\プリセット";
    CreateDirectoryW(app.c_str(), nullptr);  // すでにあれば失敗するが、それでよい
    CreateDirectoryW(dir.c_str(), nullptr);
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return L"";
    return dir;
}

bool read_whole_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart <= 8 * 1024 * 1024;
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

namespace {
enum class Wrote { Ok, Failed, NotOpened };
// create: CREATE_NEW (あれば開けない) / CREATE_ALWAYS (あれば空にして上書き)
Wrote write_file(const std::wstring& path, const std::string& data, DWORD create) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, create, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return Wrote::NotOpened;
    DWORD put = 0;
    const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &put, nullptr) && put == data.size();
    return CloseHandle(h) && ok ? Wrote::Ok : Wrote::Failed;
}
}  // namespace

bool write_whole_file(const std::wstring& path, const std::string& data) {
    // 直接上書きすると、途中で失敗したとき (容量不足など) に前のプリセットまで失う。隣に全部書けてから、名前を置き換える
    const std::wstring temp = path + L".tmp";
    const Wrote r = write_file(temp, data, CREATE_NEW);
    if (r == Wrote::Ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    if (r != Wrote::NotOpened) DeleteFileW(temp.c_str());
    if (r == Wrote::Failed) return false;
    return write_file(path, data, CREATE_ALWAYS) == Wrote::Ok;  // 隣に作れない・名前を置き換えられない所では、直接書く
}

bool file_stamp(const std::wstring& path, std::uint64_t& time, std::uint64_t& size) {
    time = size = 0;
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return false;
    time = (static_cast<std::uint64_t>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
    size = (static_cast<std::uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    return true;
}

void local_time(int& year, int& month, int& day, int& hour, int& minute, int& second) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    year = t.wYear;
    month = t.wMonth;
    day = t.wDay;
    hour = t.wHour;
    minute = t.wMinute;
    second = t.wSecond;
}

bool ask_save_path(HWND owner, const std::wstring& initial_dir, const std::wstring& default_name, std::wstring& path,
                   std::wstring& error) {
    std::vector<wchar_t> buf(32768, L'\0');
    default_name.copy(buf.data(), std::min<std::size_t>(default_name.size(), buf.size() - 1));
    static const wchar_t filter[] = L"LuminousGlow プリセット (*.lgpreset)\0*.lgpreset\0すべて (*.*)\0*.*\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = (owner && IsWindow(owner)) ? owner : nullptr;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrInitialDir = initial_dir.empty() ? nullptr : initial_dir.c_str();
    ofn.lpstrTitle = L"LuminousGlow: 設定を保存";
    ofn.lpstrDefExt = L"lgpreset";
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (GetSaveFileNameW(&ofn)) {
        path = buf.data();
        return !path.empty();
    }
    const DWORD code = CommDlgExtendedError();
    if (code != 0) error = L"保存の窓を出せなかった (CommDlgExtendedError=" + std::to_wstring(code) + L")";
    return false;
}

namespace {
void (*g_after)() = nullptr;
UINT_PTR g_after_timer = 0;

void CALLBACK after_timer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    if (id == g_after_timer) g_after_timer = 0;
    void (*fn)() = g_after;
    g_after = nullptr;
    if (fn) fn();
}
}  // namespace

bool run_after_current(void (*fn)()) {
    g_after = fn;
    if (g_after_timer) return true;
    // スレッドのタイマー (窓なし)。本体のメッセージの処理で、ボタンの呼び出しが終わったあとに after_timer が呼ばれる
    g_after_timer = SetTimer(nullptr, 0, 0, after_timer);
    if (!g_after_timer) g_after = nullptr;
    return g_after_timer != 0;
}

void cancel_after_current() {
    if (g_after_timer) KillTimer(nullptr, g_after_timer);
    g_after_timer = 0;
    g_after = nullptr;
}

}  // namespace deepglow::win
