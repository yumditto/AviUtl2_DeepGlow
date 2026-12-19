#include "user_files.hpp"

#include <windows.h>
#include <shlobj.h>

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
    const std::wstring app = base + L"\\Lumina Glow";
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

bool write_new_file(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &put, nullptr) && put == data.size();
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

bool file_exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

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

}  // namespace deepglow::win
