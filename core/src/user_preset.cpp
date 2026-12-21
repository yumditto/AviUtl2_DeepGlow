#include "deepglow/user_preset.hpp"

#include <cstdio>

#include "deepglow/presets.hpp"

namespace deepglow {

namespace {
const std::string kHeader = "[LuminousGlow プリセット]";
const std::string kHeaderOld = "[Lumina Glow プリセット]";  // 1.6.x (名前を変える前) のファイルも読む

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

// 値に改行が入っていたら空白にする (1 行に 1 項目の形を守る)
std::string one_line(const std::string& s) {
    std::string o = s;
    for (auto& c : o)
        if (c == '\r' || c == '\n') c = ' ';
    return o;
}
}  // namespace

bool user_preset_includes_group(const std::wstring& group) { return group != L"プリセット" && group != L"診断"; }

std::string format_user_preset(const std::vector<UserPresetEntry>& entries, const std::wstring& version) {
    std::string out = "\xEF\xBB\xBF" + kHeader + "\r\n";
    out += "# LuminousGlow " + to_utf8(version) + " で保存。「設定名=値」を 1 行ずつ。プリセットの「カスタム (ファイル)」で読み込む\r\n";
    for (const auto& e : entries) {
        const std::string key = one_line(to_utf8(e.key));
        if (key.empty() || key.find('=') != std::string::npos) continue;
        out += key + "=" + one_line(e.value) + "\r\n";
    }
    return out;
}

bool parse_user_preset(const std::string& text, std::vector<UserPresetEntry>& out) {
    out.clear();
    std::string s = text;
    if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
    bool header = false;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        std::size_t end = s.find('\n', pos);
        if (end == std::string::npos) end = s.size();
        const std::string line = trim(s.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (!header) {
            if (line != kHeader && line != kHeaderOld) return false;  // 1 つ目の中身のある行が見出しでなければ違うファイル
            header = true;
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::wstring key = from_utf8(trim(line.substr(0, eq)));
        const std::string value = trim(line.substr(eq + 1));
        bool replaced = false;
        for (auto& e : out)
            if (e.key == key) {
                e.value = value;
                replaced = true;
            }
        if (!replaced) out.push_back({key, value});
    }
    return header;
}

std::wstring user_preset_file_name(int year, int month, int day, int hour, int minute, int second, int n) {
    char buf[64];
    if (n >= 2)
        std::snprintf(buf, sizeof buf, "_%04d-%02d-%02d_%02d%02d%02d_%d", year, month, day, hour, minute, second, n);
    else
        std::snprintf(buf, sizeof buf, "_%04d-%02d-%02d_%02d%02d%02d", year, month, day, hour, minute, second);
    return L"プリセット" + from_utf8(buf) + kUserPresetExtension;
}

}  // namespace deepglow
