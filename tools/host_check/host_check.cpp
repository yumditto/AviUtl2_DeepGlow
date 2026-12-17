// プラグインを本体の代わりに読み込んで、公開関数を呼び、設定一覧 (items) をたどって表示する確認用プログラム。
// 本体が起動時に読む部分 (GetFilterPluginTable と items の中身) に、プラグイン側の壊れが無いかを見る。
// 使い方 (Linux): wine64 host_check.exe DeepGlow2.auf2
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cwchar>

#include <windows.h>

#include "filter2.h"
#include "logger2.h"

namespace {
void log_fn(LOG_HANDLE*, LPCWSTR m) { std::wprintf(L"  [log] %ls\n", m); }
LOG_HANDLE g_log = {log_fn, log_fn, log_fn, log_fn, log_fn};

struct Header {
    LPCWSTR type;
    LPCWSTR name;
};
}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    HMODULE dll = LoadLibraryW(argv[1]);
    if (!dll) {
        std::wprintf(L"LoadLibrary 失敗 %lu\n", GetLastError());
        return 1;
    }
    auto init_logger = reinterpret_cast<void (*)(LOG_HANDLE*)>(GetProcAddress(dll, "InitializeLogger"));
    auto init = reinterpret_cast<bool (*)(DWORD)>(GetProcAddress(dll, "InitializePlugin"));
    auto table_fn = reinterpret_cast<FILTER_PLUGIN_TABLE* (*)()>(GetProcAddress(dll, "GetFilterPluginTable"));
    auto uninit = reinterpret_cast<void (*)()>(GetProcAddress(dll, "UninitializePlugin"));
    if (init_logger) init_logger(&g_log);
    if (init && !init(2000000)) std::wprintf(L"InitializePlugin が false\n");
    if (!table_fn) return 1;
    FILTER_PLUGIN_TABLE* t = table_fn();
    std::wprintf(L"name=%ls label=%ls flag=%d\n", t->name, t->label, t->flag);
    int count = 0, bad = 0;
    for (void** it = t->items; *it; ++it, ++count) {
        const Header* h = static_cast<const Header*>(*it);
        if (!h->type || !h->name) {
            std::wprintf(L"  #%d type/name が null\n", count);
            ++bad;
            continue;
        }
        std::wprintf(L"  #%02d %-12ls %ls", count, h->type, h->name);
        if (!wcscmp(h->type, L"track2")) {
            auto* p = static_cast<FILTER_ITEM_TRACK*>(*it);
            std::wprintf(L"  値=%g 範囲=%g〜%g 刻み=%g", p->value, p->s, p->e, p->step);
            if (p->value < p->s || p->value > p->e) { std::wprintf(L"  ← 既定値が範囲外"); ++bad; }
        } else if (!wcscmp(h->type, L"select")) {
            auto* p = static_cast<FILTER_ITEM_SELECT*>(*it);
            int n = 0;
            bool found = false;
            for (auto* l = p->list; l->name; ++l, ++n) found |= l->value == p->value;
            std::wprintf(L"  選択肢=%d 既定=%d", n, p->value);
            if (!found) { std::wprintf(L"  ← 既定値が選択肢に無い"); ++bad; }
        } else if (!wcscmp(h->type, L"hiderule")) {
            auto* p = static_cast<FILTER_ITEM_HIDE_RULE*>(*it);
            std::wprintf(L"  条件=%ls op=%d 値=%d", p->condition_name ? p->condition_name : L"(null)",
                         static_cast<int>(p->condition_operator), p->condition_value);
            // 対象と条件の項目が一覧にあるか
            bool target = false, cond = !p->condition_name || !wcscmp(p->condition_name, L"filter");
            for (void** j = t->items; *j; ++j) {
                const Header* o = static_cast<const Header*>(*j);
                if (o == h || !wcscmp(o->type, L"hiderule")) continue;
                target |= !wcscmp(o->name, p->name);
                cond |= p->condition_name && !wcscmp(o->name, p->condition_name);
            }
            if (!target || !cond) { std::wprintf(L"  ← 対象か条件の項目が見つからない"); ++bad; }
        } else if (!wcscmp(h->type, L"colorlist")) {
            auto* p = static_cast<FILTER_ITEM_COLOR_LIST<8>*>(*it);
            std::wprintf(L"  flag=%d max=%d num=%d", p->flag, p->max_num, p->num);
            for (int i = 0; i < p->num; ++i) std::wprintf(L" [%02x%02x%02x@%u]", p->value[i].color.r, p->value[i].color.g, p->value[i].color.b, p->value[i].position);
        } else if (!wcscmp(h->type, L"color2")) {
            auto* p = static_cast<FILTER_ITEM_COLOR*>(*it);
            std::wprintf(L"  色=%06x flag=%d", p->value.code & 0xffffff, p->flag);
        }
        std::wprintf(L"\n");
    }
    // 名前の重複 (保存に使われるので重複は不可)
    for (void** i = t->items; *i; ++i) {
        const Header* a = static_cast<const Header*>(*i);
        if (!wcscmp(a->type, L"hiderule") || !wcscmp(a->type, L"group")) continue;
        for (void** j = i + 1; *j; ++j) {
            const Header* b = static_cast<const Header*>(*j);
            if (!wcscmp(b->type, L"hiderule") || !wcscmp(b->type, L"group")) continue;
            if (!wcscmp(a->name, b->name)) { std::wprintf(L"  名前が重複: %ls\n", a->name); ++bad; }
        }
    }
    std::wprintf(L"items=%d 問題=%d\n", count, bad);
    if (uninit) uninit();
    FreeLibrary(dll);
    return bad ? 1 : 0;
}
