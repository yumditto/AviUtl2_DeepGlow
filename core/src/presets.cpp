#include "deepglow/presets.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace deepglow {

const std::vector<Preset>& presets() {
    // 1.4.0 の配布物 (LuminaGlow.auf2) から取り出した値。名前は 1.4.5〜1.4.7 で変えた (1.4.7: 元の意味のカタカナ英語。値は同じ)
    static const std::vector<Preset> list = {
        {L"スタンダード", {}},
        {L"ソフトグロー", {{L"半径", L"60"}, {L"露出", L"-0.5"}, {L"減衰", L"2.6"}, {L"トーンマッピング", L"ソフト"}}},
        {L"ネオン", {{L"半径", L"100"}, {L"減衰", L"1.9"}, {L"彩度の偏り", L"0.5"}, {L"トーンマッピング", L"ソフト"}}},
        {L"ハイライト",
         {{L"半径", L"200"}, {L"露出", L"1.5"}, {L"しきい値", L"0.75"}, {L"しきい値の幅", L"0.2"}, {L"トーンマッピング", L"ソフト"}}},
        {L"フレイム",
         {{L"半径", L"150"},
          {L"露出", L"0.5"},
          {L"ティント", L"マルチカラー"},
          {L"芯の色", L"ffffff"},
          {L"中間の色", L"ffb040"},
          {L"外側の色", L"ff3010"},
          {L"中間の位置", L"0.4"},
          {L"トーンマッピング", L"フィルミック"}}},
        {L"アナモルフィック",
         {{L"半径", L"80"},
          {L"露出", L"-0.5"},
          {L"筋::有効", L"1"},
          {L"筋::長さ", L"6"},
          {L"筋::太さ", L"0.15"},
          {L"筋::色", L"4a8cff"},
          {L"筋::しきい値", L"0.7"}}},
        {L"ドリーム",
         {{L"半径", L"250"},
          {L"露出", L"-1.5"},
          {L"減衰", L"1.6"},
          {L"ティント", L"オーバーレイ"},
          {L"ティントの色", L"ffc0e0"},
          {L"ティントの強さ", L"0.6"},
          {L"トーンマッピング", L"ソフト"}}},
        {L"クロマティック", {{L"半径", L"150"}, {L"色収差", L"ずらし (放射状)"}, {L"色収差のずれ", L"20"}}},
        {L"シネマ",
         {{L"半径", L"250"},
          {L"露出", L"1"},
          {L"減衰", L"1.8"},
          {L"しきい値", L"0.5"},
          {L"色収差", L"半径 (True)"},
          {L"色収差の強さ", L"30"},
          {L"ティント", L"乗算"},
          {L"ティントの色", L"ffd8a8"},
          {L"ティントの強さ", L"0.5"},
          {L"トーンマッピング", L"シネマ"}}},
        {L"スターバースト",
         {{L"半径", L"40"},
          {L"光条::有効", L"1"},
          {L"光条::本数", L"8 本"},
          {L"光条::長さ", L"8"},
          {L"光条::短い方の長さ", L"50"},
          {L"光条::しきい値", L"0.7"}}},
        {L"ゴッドレイ",
         {{L"半径", L"30"}, {L"光芒::有効", L"1"}, {L"光芒::長さ", L"60"}, {L"光芒::しきい値", L"0.3"}, {L"光芒::ムラ", L"70"}}},
    };
    return list;
}

const std::vector<const wchar_t*>& preset_reset_groups() {
    static const std::vector<const wchar_t*> g = {L"グロー", L"スタイル", L"アナモルフィック", L"光条", L"光芒"};
    return g;
}

const std::vector<const wchar_t*>& preset_reset_items() {
    static const std::vector<const wchar_t*> g = {L"しきい値の種類", L"しきい値", L"しきい値の幅", L"彩度の偏り", L"トーンマッピング",
                                                L"トーンマッピングの強さ"};
    return g;
}

namespace {
std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
}  // namespace

bool parse_number(const std::string& s, double& out) {
    const std::string t = trim(s);
    if (t.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (end != t.c_str() + t.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

int decimals_of(const std::string& s) {
    double v = 0.0;
    if (!parse_number(s, v)) return -1;
    const std::string t = trim(s);
    const auto dot = t.find('.');
    if (dot == std::string::npos) return 0;
    int n = 0;
    for (std::size_t i = dot + 1; i < t.size() && std::isdigit(static_cast<unsigned char>(t[i])); ++i) ++n;
    return n;
}

int decimals_for_step(double step) {
    if (!(step > 0.0) || !std::isfinite(step)) return 2;
    int d = 0;
    while (d < 6 && std::fabs(step * std::pow(10.0, d) - std::round(step * std::pow(10.0, d))) > 1e-9) ++d;
    return d;
}

std::string format_fixed(double v, int decimals) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals < 0 ? 0 : decimals, v);
    std::string s = buf;
    // "-0" / "-0.00" は符号を外す
    if (!s.empty() && s[0] == '-') {
        bool zero = true;
        for (std::size_t i = 1; i < s.size(); ++i)
            if (s[i] != '0' && s[i] != '.') zero = false;
        if (zero) s.erase(0, 1);
    }
    return s;
}

std::string format_track(double v, const std::string& current, double step) {
    int d = decimals_of(current);
    if (d < 0) d = decimals_for_step(step);
    return format_fixed(v, d);
}

bool parse_color(const std::string& s, unsigned& rgb) {
    std::string t = trim(s);
    if (t.empty()) return false;
    int base = 16;
    if (t[0] == '#') t.erase(0, 1);
    else if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t.erase(0, 2);
    else {
        bool hex = false;
        for (char c : t)
            if (std::isalpha(static_cast<unsigned char>(c))) hex = true;
        if (!hex && t.size() != 6) base = 10;
    }
    char* end = nullptr;
    const unsigned long v = std::strtoul(t.c_str(), &end, base);
    if (end != t.c_str() + t.size()) return false;
    rgb = static_cast<unsigned>(v & 0xffffff);
    return true;
}

std::string format_color(unsigned rgb, const std::string& current) {
    const std::string t = trim(current);
    std::string prefix;
    std::string body = t;
    if (!t.empty() && t[0] == '#') prefix = "#", body = t.substr(1);
    else if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) prefix = t.substr(0, 2), body = t.substr(2);
    bool upper = false;
    for (char c : body)
        if (c >= 'A' && c <= 'F') upper = true;
    char buf[16];
    if (body.size() == 8) std::snprintf(buf, sizeof(buf), upper ? "%02X%06X" : "%02x%06x", 0xff, rgb & 0xffffff);
    else std::snprintf(buf, sizeof(buf), upper ? "%06X" : "%06x", rgb & 0xffffff);
    return prefix + buf;
}

std::string to_utf8(const std::wstring& w) {
    std::string out;
    for (std::size_t i = 0; i < w.size(); ++i) {
        unsigned long c = static_cast<unsigned long>(w[i]);
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size()) {  // UTF-16 のサロゲート (Windows)
            const unsigned long lo = static_cast<unsigned long>(w[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::wstring from_utf8(const std::string& s) {
    std::wstring out;
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        unsigned long c = b;
        int n = 0;
        if (b >= 0xF0) c = b & 0x07, n = 3;
        else if (b >= 0xE0) c = b & 0x0F, n = 2;
        else if (b >= 0xC0) c = b & 0x1F, n = 1;
        ++i;
        for (int k = 0; k < n && i < s.size(); ++k, ++i) c = (c << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
        if (c >= 0x10000 && sizeof(wchar_t) == 2) {
            c -= 0x10000;
            out += static_cast<wchar_t>(0xD800 + (c >> 10));
            out += static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
        } else {
            out += static_cast<wchar_t>(c);
        }
    }
    return out;
}

namespace {
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
void add_unique(std::vector<std::string>& v, std::string s) {
    for (const auto& x : v)
        if (x == s) return;
    v.push_back(std::move(s));
}
std::string trim_zeros(std::string s) {
    if (s.find('.') == std::string::npos) return s;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0") s = "0";
    return s;
}
}  // namespace

std::vector<std::string> track_candidates(double v, double step, const std::string& current) {
    int d = decimals_for_step(step);
    const auto dot = current.find('.');
    if (dot != std::string::npos) {
        d = 0;
        for (std::size_t i = dot + 1; i < current.size() && is_digit(current[i]); ++i) ++d;
        d = std::min(d, 9);
    }
    std::vector<std::string> out{format_fixed(v, d)};
    add_unique(out, trim_zeros(format_fixed(v, decimals_for_step(step))));
    return out;
}

std::vector<std::string> check_candidates(bool on, const std::string& current) {
    const std::string word = on ? "true" : "false", digit = on ? "1" : "0";
    if (current == "true" || current == "false") return {word, digit};
    return {digit, word};
}

std::vector<std::string> color_candidates(unsigned rgb, const std::string& current) {
    bool upper = false;
    for (char c : current)
        if (c >= 'A' && c <= 'F') upper = true;
    char buf[16];
    std::snprintf(buf, sizeof(buf), upper ? "%06X" : "%06x", rgb & 0xFFFFFFu);
    const std::string hex6 = buf;
    bool hex8 = current.size() == 8;
    for (char c : current)
        if (!is_hex(c)) hex8 = false;
    if (!hex8) return {hex6};
    return {hex6 + current.substr(6), hex6};
}

std::vector<std::string> select_candidates(int value, const std::string& name, const std::string& current) {
    bool numeric = !current.empty();
    for (std::size_t i = 0; i < current.size(); ++i) {
        const char c = current[i];
        if (!(is_digit(c) || (i == 0 && (c == '+' || c == '-') && current.size() > 1))) numeric = false;
    }
    const std::string num = std::to_string(value);
    std::vector<std::string> out{numeric ? num : name};
    add_unique(out, numeric ? name : num);
    return out;
}

}  // namespace deepglow
