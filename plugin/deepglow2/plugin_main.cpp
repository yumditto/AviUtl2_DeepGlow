//----------------------------------------------------------------------------------
//  LuminousGlow for AviUtl ExEdit2  (1.7.0 で Lumina Glow から名前を変えた。旧称 DeepGlow2)
//
//  オブジェクトのフィルタ効果としても、フィルタオブジェクト (画面全体) としても使う。
//  オブジェクトのときは、光が切れないよう半径に合わせて画像を広げる (余白)。
//  処理は GPU (gpu/pipeline) で、計画 (段数・重み・余白) は core の make_glow_plan で決める。
//
//  1.4.1・1.4.2 は、1.4.0 までのソースが失われたため S7 のソースから作り直した版。設定項目 (名前・範囲・初期値・
//  非表示条件)・プリセット・シェーダは 1.4.0 の配布物から取り出したものと同じ。C++ 側の計算は、1.4.0 を
//  疑似 GPU で動かして比べ (tools/emu_compare)、GPU に渡す数値が 1.4.0 とビット単位で同じになるようにしてある。
//  1.4.3 は見た目を変えない軽量化: 光の元が 0 の所 (オブジェクトの余白など) は読まずに 0 を書く。
//  出力は 1.4.0 と画素まで同じ (tools/emu_compare/pixels.py で確認)。
//  1.4.4 は、スライダーで大きさが変わるたびに作業用テクスチャが溜まって GPU のメモリがあふれるのを直した版 (S17)。
//  1.4.5 は、グループの並びとプリセットの名前を変えた版 (S18。設定名・値・計算は同じ)。1.4.6 はプリセットの名前をひらがな混じりに、1.4.7 は元の意味のカタカナ英語に
//  (float の丸め方まで。式の順番を変えるときは emu_compare で確かめること)。
//  1.8.2 は点検の版 (S25): 余白を「光が見えなくなる所まで」に縦横別で決め直した (core の margin.cpp) ほか、失敗したときの
//  後始末と、同じ見た目での軽量化。1.8.1 とは絵の大きさが違うことがあるので、emu_compare は PIXELS_TOL=1 で比べる。
//  1.9.0 は本家 Deep Glow 2 にあって無かったものを足した版 (S26): レイヤーの形の絞り、レンズダートの色・範囲・レイヤー、
//  トーンマッピングの種類と強さ、確認用の表示、ソフトライト。どれも初期値では 1.8.2 と画素まで同じ (pixels.py で確認)。
//----------------------------------------------------------------------------------
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "aviutl2_sdk.hpp"
#include "deepglow/color_space.hpp"
#include "deepglow/effects.hpp"
#include "deepglow/glow_plan.hpp"
#include "deepglow/mask.hpp"
#include "deepglow/plan.hpp"
#include "deepglow/pool_policy.hpp"
#include "deepglow/presets.hpp"
#include "deepglow/user_preset.hpp"
#include "gpu/pipeline.hpp"
#include "log.hpp"
#include "iris_image.hpp"
#include "user_files.hpp"

using namespace deepglow::win;

#define DG_VERSION L"1.10.0"
#define DG_LOG L"[LuminousGlow] "

#ifdef DEEPGLOW_NO_BUTTONS
#define DG_BUTTON(x)
#define DG_PRESET(x)
#else
#define DG_BUTTON(x) x,
#define DG_PRESET(x) x,
#endif
// 1 つの項目に 2 つ目の非表示の条件を付ける (どれかに当てはまれば隠れる)。0.4.0 が本体の起動時に落ちたとき (S5) に疑った
// 作りなので、1.8.0 の確認用の版で実機の起動と動きを確かめてから入れた (1.8.1)。ボタンなし版は、古い本体で起動できない
// ときの控えなので使わない (欄が隠れないだけ)
#ifdef DEEPGLOW_NO_BUTTONS
#define DG_HIDE2(x)
#else
#define DG_HIDE2(x) x,
#endif

namespace {

bool func_proc_video(FILTER_PROC_VIDEO* video);
#ifndef DEEPGLOW_NO_BUTTONS
void apply_preset(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
void save_user_preset(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
void dump_settings_cb(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
void reset_group(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR group);
#endif

// 本体から呼ばれる関数の中で投げられた例外 (メモリ不足など) を外へ出さない。出すと本体ごと落ちる (1.8.2)
template <class Fn>
void guarded(const wchar_t* where, Fn&& fn) noexcept {
    try {
        fn();
    } catch (...) {
        static int count = 0;  // 毎フレーム起きても、ログを埋めない
        if (count++ < 10) log_error(DG_LOG L"%ls: 処理を続けられなかった (メモリ不足など)", where);
    }
}

#ifndef DEEPGLOW_NO_BUTTONS
// ボタンの呼び出し口
template <void (*Fn)(EDIT_SECTION*, OBJECT_HANDLE, LPCWSTR, LPCWSTR)>
void button(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item) {
    guarded(L"ボタン", [&] { Fn(edit, object, effect, item); });
}
#endif

//---------------------------------------------------------------------
//  設定項目 (名前は保存に使われるので、出した後は変えない)。
//  1.4.0 の配布物から取り出した名前・範囲・初期値・非表示条件と同じ。グループの並びは 1.4.5 で変えた (items の上の注記)。
//  「キー::表示名」と書くと画面には表示名だけが出る (S12)
//---------------------------------------------------------------------
enum View { kFinal = 0, kGlowOnly = 1, kGlowInput = 2, kIrisForm = 3, kDirtImage = 4, kDirtRange = 5, kDirtOnly = 6 };  // 3 から後は 1.9.0
enum CaMode { kCaNone = 0, kCaRadius = 1, kCaShiftRadial = 2, kCaShiftParallel = 3 };
using Op = FILTER_ITEM_HIDE_RULE::OPERATOR;

constexpr wchar_t kImageFilter[] =
    L"画像 (*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff\0すべて (*.*)\0*.*\0";

#ifndef DEEPGLOW_NO_BUTTONS
auto group_preset = FILTER_ITEM_GROUP(L"プリセット", false);
#endif
#ifndef DEEPGLOW_NO_BUTTONS
constexpr wchar_t kUserPresetName[] = L"カスタム (ファイル)";
constexpr wchar_t kUserPresetFilter[] = L"LuminousGlow プリセット (*.lgpreset)\0*.lgpreset\0すべて (*.*)\0*.*\0";
// 選択肢の名前は core の presets() の名前 (1.4.5〜1.4.7 で変更。値 0〜10 は同じ)。1.6.0 で「カスタム (ファイル)」(値 100) を足した
FILTER_ITEM_SELECT::ITEM* preset_kind_list = [] {
    static std::vector<FILTER_ITEM_SELECT::ITEM> list;
    const auto& p = deepglow::presets();
    for (std::size_t i = 0; i < p.size(); ++i) list.push_back({p[i].name, static_cast<int>(i)});
    list.push_back({kUserPresetName, deepglow::kUserPresetValue});  // 1.6.0: 自作プリセットのファイル
    list.push_back({nullptr, 0});
    return list.data();
}();
#endif
#ifndef DEEPGLOW_NO_BUTTONS
auto preset_kind = FILTER_ITEM_SELECT(L"プリセット::種類", 0, preset_kind_list);
#endif
#ifndef DEEPGLOW_NO_BUTTONS
auto preset_apply = FILTER_ITEM_BUTTON(L"プリセット::適用", button<apply_preset>);
// 1.6.0: 自作プリセット。「設定を保存」(1.6.1 で名前を変え、保存先とファイル名を選べるようにした) でファイルを作り、
// 種類「カスタム (ファイル)」でファイルを選んで「適用」すると読み込む
auto preset_file = FILTER_ITEM_FILE(L"プリセット::ファイル", L"", kUserPresetFilter);
auto preset_save = FILTER_ITEM_BUTTON(L"プリセット::設定を保存", button<save_user_preset>);
auto hide_81 = FILTER_ITEM_HIDE_RULE(L"プリセット::ファイル", L"プリセット::種類", Op::NOT_EQUAL, deepglow::kUserPresetValue);
#endif
auto group_glow = FILTER_ITEM_GROUP(L"グロー");
// 1.5.0: 「絞り (アイリス)」を足した (段と重みは指数と同じで、外側の光を絞りの形にする)
FILTER_ITEM_SELECT::ITEM glow_mode_list[] = {{L"指数 (物理的)", 0}, {L"ガウス", 1}, {L"絞り (アイリス)", 2}, {nullptr, 0}};
auto glow_mode = FILTER_ITEM_SELECT(L"グロー::種類", 0, glow_mode_list);
auto radius = FILTER_ITEM_TRACK(L"半径", 100.0, 0.0, 3000.0, 0.1);
auto radius_r = FILTER_ITEM_TRACK(L"半径の倍率R", 1.0, 0.0, 4.0, 0.001);
auto radius_g = FILTER_ITEM_TRACK(L"半径の倍率G", 1.0, 0.0, 4.0, 0.001);
auto radius_b = FILTER_ITEM_TRACK(L"半径の倍率B", 1.0, 0.0, 4.0, 0.001);
auto exposure = FILTER_ITEM_TRACK(L"露出", 0.0, -10.0, 10.0, 0.01);
auto reveal_amount = FILTER_ITEM_TRACK(L"グロー::出現", 100.0, 0.0, 100.0, 0.1);
auto falloff = FILTER_ITEM_TRACK(L"減衰", 2.0, 0.5, 4.0, 0.01);
// 絞り (1.5.0): 種類が「絞り」のときだけ出す
// 1.8.0: 形を画像から作る (ハート・星など)。既定は今までと同じ多角形。1.9.0: 別のレイヤー (図形・テキスト・動画) からも作る
FILTER_ITEM_SELECT::ITEM iris_shape_list[] = {{L"多角形", 0}, {L"画像", 1}, {L"別のレイヤー", 2}, {nullptr, 0}};
auto iris_shape = FILTER_ITEM_SELECT(L"絞り::形", 0, iris_shape_list);
auto iris_file = FILTER_ITEM_FILE(L"絞り::形の画像", L"", kImageFilter);
FILTER_ITEM_SELECT::ITEM iris_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto iris_ref = FILTER_ITEM_SELECT(L"絞り::レイヤーの指定", 0, iris_ref_list);
auto iris_layer = FILTER_ITEM_TRACK(L"絞り::レイヤー", -1.0, -100.0, 999.0, 1.0);
auto iris_effects = FILTER_ITEM_CHECK(L"絞り::レイヤーの効果も使う", true);
FILTER_ITEM_SELECT::ITEM iris_source_list[] = {{L"自動", 0}, {L"明るさ", 1}, {L"不透明度", 2}, {nullptr, 0}};
auto iris_source = FILTER_ITEM_SELECT(L"絞り::形の取り方", 0, iris_source_list);
auto iris_blades = FILTER_ITEM_TRACK(L"絞り::羽根の数", 6.0, 3.0, 16.0, 1.0);
auto iris_round = FILTER_ITEM_TRACK(L"絞り::丸み", 0.0, 0.0, 100.0, 0.1);
auto iris_rotation = FILTER_ITEM_TRACK(L"絞り::回転", 0.0, -360.0, 360.0, 0.01);
// 1.5.1: 0 で 1.5.0 と同じ。上げると、光の外側に縁のくっきりした絞りの形が出る
auto iris_edge = FILTER_ITEM_TRACK(L"絞り::輪郭のくっきり", 0.0, 0.0, 100.0, 0.1);
// 1.10.0: 重なりの数 0 = 自動 (半径に合わせて 2 倍おき。1.9.0 までと同じ)。間隔は数を決めたときだけ効く
auto iris_count = FILTER_ITEM_TRACK(L"絞り::重なりの数", 0.0, 0.0, 32.0, 1.0);
auto iris_spacing = FILTER_ITEM_TRACK(L"絞り::重なりの間隔", 50.0, 0.0, 100.0, 0.1);
FILTER_ITEM_SELECT::ITEM iris_detail_list[] = {{L"自動 (軽い)", 0}, {L"1/2", 1}, {L"フル (元の解像度)", 2}, {nullptr, 0}};
auto iris_detail = FILTER_ITEM_SELECT(L"絞り::解像度", 0, iris_detail_list);
FILTER_ITEM_SELECT::ITEM blend_mode_list[] = {{L"加算", 0}, {L"スクリーン", 1}, {L"比較(明)", 2}, {nullptr, 0}};
auto blend_mode = FILTER_ITEM_SELECT(L"合成モード", 0, blend_mode_list);
// 減衰は指数・絞りで使う (1.5.0 で「指数のときだけ」から「ガウスでないとき」に)
auto hide_1 = FILTER_ITEM_HIDE_RULE(L"減衰", L"グロー::種類", Op::EQUAL, 1);
auto hide_77 = FILTER_ITEM_HIDE_RULE(L"絞り::羽根の数", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_78 = FILTER_ITEM_HIDE_RULE(L"絞り::丸み", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_79 = FILTER_ITEM_HIDE_RULE(L"絞り::回転", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_80 = FILTER_ITEM_HIDE_RULE(L"絞り::輪郭のくっきり", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_83 = FILTER_ITEM_HIDE_RULE(L"絞り::形", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_84 = FILTER_ITEM_HIDE_RULE(L"絞り::形の画像", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_88 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤーの指定", L"絞り::形", Op::NOT_EQUAL, 2);
auto hide_89 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤー", L"絞り::形", Op::NOT_EQUAL, 2);
auto hide_90 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤーの効果も使う", L"絞り::形", Op::NOT_EQUAL, 2);
auto hide_91 = FILTER_ITEM_HIDE_RULE(L"絞り::形の取り方", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_107 = FILTER_ITEM_HIDE_RULE(L"絞り::重なりの数", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_108 = FILTER_ITEM_HIDE_RULE(L"絞り::重なりの間隔", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_109 = FILTER_ITEM_HIDE_RULE(L"絞り::解像度", L"グロー::種類", Op::NOT_EQUAL, 2);
#ifndef DEEPGLOW_NO_BUTTONS
auto hide_85 = FILTER_ITEM_HIDE_RULE(L"絞り::形の画像", L"絞り::形", Op::NOT_EQUAL, 1);
auto hide_86 = FILTER_ITEM_HIDE_RULE(L"絞り::羽根の数", L"絞り::形", Op::GREATER, 0);
auto hide_92 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤーの指定", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_93 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤー", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_94 = FILTER_ITEM_HIDE_RULE(L"絞り::レイヤーの効果も使う", L"グロー::種類", Op::NOT_EQUAL, 2);
auto hide_95 = FILTER_ITEM_HIDE_RULE(L"絞り::形の取り方", L"絞り::形", Op::EQUAL, 0);
#endif
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_glow = FILTER_ITEM_BUTTON(L"グロー::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"グロー"); }); });
#endif
auto group_input = FILTER_ITEM_GROUP(L"入力");
FILTER_ITEM_SELECT::ITEM threshold_mode_list[] = {{L"最大成分", 0}, {L"輝度", 1}, {L"RGBごと", 2}, {nullptr, 0}};
auto threshold_mode = FILTER_ITEM_SELECT(L"しきい値の種類", 0, threshold_mode_list);
auto threshold = FILTER_ITEM_TRACK(L"しきい値", 0.0, 0.0, 1.0, 0.001);
auto threshold_soft = FILTER_ITEM_TRACK(L"しきい値の幅", 0.25, 0.0, 1.0, 0.001);
auto saturation_bias = FILTER_ITEM_TRACK(L"彩度の偏り", 0.0, -1.0, 1.0, 0.001);
FILTER_ITEM_SELECT::ITEM mask_mode_list[] = {{L"なし", 0}, {L"アルファ", 1}, {L"輝度", 2}, {nullptr, 0}};
auto mask_mode = FILTER_ITEM_SELECT(L"入力::マスク", 0, mask_mode_list);
FILTER_ITEM_SELECT::ITEM mask_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto mask_ref = FILTER_ITEM_SELECT(L"マスクのレイヤーの指定", 0, mask_ref_list);
auto mask_layer = FILTER_ITEM_TRACK(L"マスクのレイヤー", -1.0, -100.0, 999.0, 1.0);
FILTER_ITEM_SELECT::ITEM mask_pos_list[] = {{L"中央に合わせる", 0}, {L"レイヤーの位置", 1}, {nullptr, 0}};
auto mask_pos = FILTER_ITEM_SELECT(L"マスクの位置", 0, mask_pos_list);
auto mask_invert = FILTER_ITEM_CHECK(L"マスクを反転", false);
// 1.9.0: そのレイヤーに付けたフィルタ効果も反映する (初期値は今までどおり、反映しない)
auto mask_effects = FILTER_ITEM_CHECK(L"マスクのレイヤーの効果も使う", false);
auto hide_2 = FILTER_ITEM_HIDE_RULE(L"マスクのレイヤーの指定", L"入力::マスク", Op::EQUAL, 0);
auto hide_3 = FILTER_ITEM_HIDE_RULE(L"マスクのレイヤー", L"入力::マスク", Op::EQUAL, 0);
auto hide_4 = FILTER_ITEM_HIDE_RULE(L"マスクの位置", L"入力::マスク", Op::EQUAL, 0);
auto hide_5 = FILTER_ITEM_HIDE_RULE(L"マスクを反転", L"入力::マスク", Op::EQUAL, 0);
auto hide_96 = FILTER_ITEM_HIDE_RULE(L"マスクのレイヤーの効果も使う", L"入力::マスク", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_input = FILTER_ITEM_BUTTON(L"入力::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"入力"); }); });
#endif
auto group_style = FILTER_ITEM_GROUP(L"スタイル");
auto aspect = FILTER_ITEM_TRACK(L"縦横比", 1.0, 0.0, 2.0, 0.001);
auto angle = FILTER_ITEM_TRACK(L"角度", 0.0, -360.0, 360.0, 0.01);
FILTER_ITEM_SELECT::ITEM ca_mode_list[] = {{L"なし", 0}, {L"半径 (True)", 1}, {L"ずらし (放射状)", 2}, {L"ずらし (平行)", 3}, {nullptr, 0}};
auto ca_mode = FILTER_ITEM_SELECT(L"色収差", 0, ca_mode_list);
auto ca_strength = FILTER_ITEM_TRACK(L"色収差の強さ", 30.0, 0.0, 200.0, 0.1);
auto ca_shift = FILTER_ITEM_TRACK(L"色収差のずれ", 10.0, 0.0, 200.0, 0.1);
auto ca_angle = FILTER_ITEM_TRACK(L"色収差の角度", 0.0, -360.0, 360.0, 0.01);
auto hide_6 = FILTER_ITEM_HIDE_RULE(L"色収差の強さ", L"色収差", Op::NOT_EQUAL, 1);
auto hide_7 = FILTER_ITEM_HIDE_RULE(L"色収差のずれ", L"色収差", Op::LESS, 2);
auto hide_8 = FILTER_ITEM_HIDE_RULE(L"色収差の角度", L"色収差", Op::NOT_EQUAL, 3);
FILTER_ITEM_SELECT::ITEM tint_mode_list[] = {{L"なし", 0}, {L"乗算", 1}, {L"オーバーレイ", 2}, {L"ソフトライト", 5}, {L"カラー化", 3}, {L"マルチカラー", 4}, {nullptr, 0}};
auto tint_mode = FILTER_ITEM_SELECT(L"ティント", 0, tint_mode_list);
auto tint_color = FILTER_ITEM_COLOR(L"ティントの色", 0, PIXEL_RGBA::FROM_CODE(0xff9a3c));
auto hide_9 = FILTER_ITEM_HIDE_RULE(L"ティントの色", L"ティント", Op::EQUAL, 4);
auto tint_inner = FILTER_ITEM_COLOR(L"芯の色", 0, PIXEL_RGBA::FROM_CODE(0xffffff));
auto tint_middle = FILTER_ITEM_COLOR(L"中間の色", 0, PIXEL_RGBA::FROM_CODE(0xffb040));
auto tint_outer = FILTER_ITEM_COLOR(L"外側の色", 0, PIXEL_RGBA::FROM_CODE(0xff3010));
auto tint_middle_pos = FILTER_ITEM_TRACK(L"中間の位置", 0.5, 0.0, 1.0, 0.001);
auto hide_10 = FILTER_ITEM_HIDE_RULE(L"芯の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_11 = FILTER_ITEM_HIDE_RULE(L"中間の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_12 = FILTER_ITEM_HIDE_RULE(L"外側の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_13 = FILTER_ITEM_HIDE_RULE(L"中間の位置", L"ティント", Op::NOT_EQUAL, 4);
auto tint_strength = FILTER_ITEM_TRACK(L"ティントの強さ", 1.0, 0.0, 1.0, 0.001);
auto hide_14 = FILTER_ITEM_HIDE_RULE(L"ティントの強さ", L"ティント", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_style = FILTER_ITEM_BUTTON(L"スタイル::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"スタイル"); }); });
#endif
auto group_streak = FILTER_ITEM_GROUP(L"アナモルフィック", false);
auto streak_on = FILTER_ITEM_CHECK(L"筋::有効", false);
auto streak_strength = FILTER_ITEM_TRACK(L"筋::強さ", 0.0, -10.0, 10.0, 0.01);
auto streak_length = FILTER_ITEM_TRACK(L"筋::長さ", 3.0, 0.1, 20.0, 0.01);
auto streak_thickness = FILTER_ITEM_TRACK(L"筋::太さ", 0.35, 0.0, 1.0, 0.001);
auto streak_angle = FILTER_ITEM_TRACK(L"筋::角度", 0.0, -360.0, 360.0, 0.01);
// 1.7.0: 筋の色の決め方。指定の色 (初期値) = 今までどおり光の色に「色」を掛ける / 元画像 = 光 (元画像) の色のまま
FILTER_ITEM_SELECT::ITEM streak_color_mode_list[] = {{L"指定の色", 0}, {L"元画像", 1}, {nullptr, 0}};
auto streak_color_mode = FILTER_ITEM_SELECT(L"筋::色の種類", 0, streak_color_mode_list);
auto streak_color = FILTER_ITEM_COLOR(L"筋::色", 0, PIXEL_RGBA::FROM_CODE(0x4a8cff));
auto streak_threshold = FILTER_ITEM_TRACK(L"筋::しきい値", 0.5, 0.0, 1.0, 0.001);
auto streak_twinkle = FILTER_ITEM_TRACK(L"筋::瞬き", 0.0, 0.0, 100.0, 0.1);
auto streak_twinkle_speed = FILTER_ITEM_TRACK(L"筋::瞬きの速さ", 3.0, 0.1, 30.0, 0.01);
auto hide_15 = FILTER_ITEM_HIDE_RULE(L"筋::強さ", L"筋::有効", Op::EQUAL, 0);
auto hide_16 = FILTER_ITEM_HIDE_RULE(L"筋::長さ", L"筋::有効", Op::EQUAL, 0);
auto hide_17 = FILTER_ITEM_HIDE_RULE(L"筋::太さ", L"筋::有効", Op::EQUAL, 0);
auto hide_18 = FILTER_ITEM_HIDE_RULE(L"筋::角度", L"筋::有効", Op::EQUAL, 0);
auto hide_19 = FILTER_ITEM_HIDE_RULE(L"筋::色", L"筋::有効", Op::EQUAL, 0);
auto hide_20 = FILTER_ITEM_HIDE_RULE(L"筋::しきい値", L"筋::有効", Op::EQUAL, 0);
auto hide_21 = FILTER_ITEM_HIDE_RULE(L"筋::瞬き", L"筋::有効", Op::EQUAL, 0);
auto hide_22 = FILTER_ITEM_HIDE_RULE(L"筋::瞬きの速さ", L"筋::有効", Op::EQUAL, 0);
auto hide_82 = FILTER_ITEM_HIDE_RULE(L"筋::色の種類", L"筋::有効", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto hide_87 = FILTER_ITEM_HIDE_RULE(L"筋::色", L"筋::色の種類", Op::EQUAL, 1);
#endif
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_streak = FILTER_ITEM_BUTTON(L"アナモルフィック::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"アナモルフィック"); }); });
#endif
auto group_rays = FILTER_ITEM_GROUP(L"光条", false);
auto rays_on = FILTER_ITEM_CHECK(L"光条::有効", false);
FILTER_ITEM_SELECT::ITEM rays_count_list[] = {{L"4 本", 4}, {L"6 本", 6}, {L"8 本", 8}, {L"12 本", 12}, {nullptr, 0}};
auto rays_count = FILTER_ITEM_SELECT(L"光条::本数", 6, rays_count_list);
auto rays_strength = FILTER_ITEM_TRACK(L"光条::強さ", 0.0, -10.0, 10.0, 0.01);
auto rays_length = FILTER_ITEM_TRACK(L"光条::長さ", 4.0, 0.1, 20.0, 0.01);
auto rays_thickness = FILTER_ITEM_TRACK(L"光条::太さ", 0.5, 0.0, 1.0, 0.001);
auto rays_falloff = FILTER_ITEM_TRACK(L"光条::減衰", 2.75, 0.5, 4.0, 0.01);
auto rays_angle = FILTER_ITEM_TRACK(L"光条::角度", 0.0, -360.0, 360.0, 0.01);
auto rays_short = FILTER_ITEM_TRACK(L"光条::短い方の長さ", 100.0, 0.0, 100.0, 0.1);
auto rays_color = FILTER_ITEM_COLOR(L"光条::色", 0, PIXEL_RGBA::FROM_CODE(0xffffff));
auto rays_threshold = FILTER_ITEM_TRACK(L"光条::しきい値", 0.6, 0.0, 1.0, 0.001);
auto hide_23 = FILTER_ITEM_HIDE_RULE(L"光条::本数", L"光条::有効", Op::EQUAL, 0);
auto hide_24 = FILTER_ITEM_HIDE_RULE(L"光条::強さ", L"光条::有効", Op::EQUAL, 0);
auto hide_25 = FILTER_ITEM_HIDE_RULE(L"光条::長さ", L"光条::有効", Op::EQUAL, 0);
auto hide_26 = FILTER_ITEM_HIDE_RULE(L"光条::太さ", L"光条::有効", Op::EQUAL, 0);
auto hide_27 = FILTER_ITEM_HIDE_RULE(L"光条::角度", L"光条::有効", Op::EQUAL, 0);
auto hide_28 = FILTER_ITEM_HIDE_RULE(L"光条::短い方の長さ", L"光条::有効", Op::EQUAL, 0);
auto hide_29 = FILTER_ITEM_HIDE_RULE(L"光条::色", L"光条::有効", Op::EQUAL, 0);
auto hide_30 = FILTER_ITEM_HIDE_RULE(L"光条::しきい値", L"光条::有効", Op::EQUAL, 0);
auto hide_31 = FILTER_ITEM_HIDE_RULE(L"光条::減衰", L"光条::有効", Op::EQUAL, 0);
auto rays_twinkle = FILTER_ITEM_TRACK(L"光条::瞬き", 0.0, 0.0, 100.0, 0.1);
auto rays_twinkle_speed = FILTER_ITEM_TRACK(L"光条::瞬きの速さ", 3.0, 0.1, 30.0, 0.01);
auto hide_32 = FILTER_ITEM_HIDE_RULE(L"光条::瞬き", L"光条::有効", Op::EQUAL, 0);
auto hide_33 = FILTER_ITEM_HIDE_RULE(L"光条::瞬きの速さ", L"光条::有効", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_rays = FILTER_ITEM_BUTTON(L"光条::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"光条"); }); });
#endif
auto group_shine = FILTER_ITEM_GROUP(L"光芒", false);
auto shine_on = FILTER_ITEM_CHECK(L"光芒::有効", false);
auto shine_strength = FILTER_ITEM_TRACK(L"光芒::強さ", 0.0, -10.0, 10.0, 0.01);
auto shine_length = FILTER_ITEM_TRACK(L"光芒::長さ", 50.0, 0.0, 95.0, 0.1);
auto shine_decay = FILTER_ITEM_TRACK(L"光芒::減衰", 2.0, 0.0, 10.0, 0.01);
auto shine_x = FILTER_ITEM_TRACK(L"光芒::X", 0.0, -10000.0, 10000.0, 0.1);
auto shine_y = FILTER_ITEM_TRACK(L"光芒::Y", 0.0, -10000.0, 10000.0, 0.1);
auto shine_color = FILTER_ITEM_COLOR(L"光芒::色", 0, PIXEL_RGBA::FROM_CODE(0xffffff));
auto shine_threshold = FILTER_ITEM_TRACK(L"光芒::しきい値", 0.5, 0.0, 1.0, 0.001);
auto shine_mura = FILTER_ITEM_TRACK(L"光芒::ムラ", 50.0, 0.0, 100.0, 0.1);
auto shine_mura_count = FILTER_ITEM_TRACK(L"光芒::ムラの細かさ", 120.0, 8.0, 720.0, 1.0);
auto shine_mura_speed = FILTER_ITEM_TRACK(L"光芒::ムラの速さ", 0.5, 0.0, 10.0, 0.01);
auto shine_seed = FILTER_ITEM_TRACK(L"光芒::シード", 0.0, 0.0, 999.0, 1.0);
auto hide_34 = FILTER_ITEM_HIDE_RULE(L"光芒::強さ", L"光芒::有効", Op::EQUAL, 0);
auto hide_35 = FILTER_ITEM_HIDE_RULE(L"光芒::長さ", L"光芒::有効", Op::EQUAL, 0);
auto hide_36 = FILTER_ITEM_HIDE_RULE(L"光芒::減衰", L"光芒::有効", Op::EQUAL, 0);
auto hide_37 = FILTER_ITEM_HIDE_RULE(L"光芒::X", L"光芒::有効", Op::EQUAL, 0);
auto hide_38 = FILTER_ITEM_HIDE_RULE(L"光芒::Y", L"光芒::有効", Op::EQUAL, 0);
auto hide_39 = FILTER_ITEM_HIDE_RULE(L"光芒::色", L"光芒::有効", Op::EQUAL, 0);
auto hide_40 = FILTER_ITEM_HIDE_RULE(L"光芒::しきい値", L"光芒::有効", Op::EQUAL, 0);
auto hide_41 = FILTER_ITEM_HIDE_RULE(L"光芒::ムラ", L"光芒::有効", Op::EQUAL, 0);
auto hide_42 = FILTER_ITEM_HIDE_RULE(L"光芒::ムラの細かさ", L"光芒::有効", Op::EQUAL, 0);
auto hide_43 = FILTER_ITEM_HIDE_RULE(L"光芒::ムラの速さ", L"光芒::有効", Op::EQUAL, 0);
auto hide_44 = FILTER_ITEM_HIDE_RULE(L"光芒::シード", L"光芒::有効", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_shine = FILTER_ITEM_BUTTON(L"光芒::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"光芒"); }); });
#endif
auto group_quality = FILTER_ITEM_GROUP(L"品質", false);
FILTER_ITEM_SELECT::ITEM blur_quality_list[] = {{L"低", 0}, {L"標準", 1}, {L"高", 2}, {nullptr, 0}};
auto blur_quality = FILTER_ITEM_SELECT(L"品質::ぼかし", 1, blur_quality_list);
FILTER_ITEM_SELECT::ITEM downsample_list[] = {{L"なし", 0}, {L"1/2", 1}, {L"1/4", 2}, {L"1/8", 3}, {nullptr, 0}};
auto downsample = FILTER_ITEM_SELECT(L"ダウンサンプリング", 0, downsample_list);
FILTER_ITEM_SELECT::ITEM upscale_list[] = {{L"なめらか", 0}, {L"ブロック", 1}, {nullptr, 0}};
auto upscale = FILTER_ITEM_SELECT(L"拡大の補間", 0, upscale_list);
auto expand = FILTER_ITEM_CHECK(L"画像を広げる", true);
auto hide_45 = FILTER_ITEM_HIDE_RULE(L"拡大の補間", L"ダウンサンプリング", Op::EQUAL, 0);
auto expand_amount = FILTER_ITEM_TRACK(L"広げる量", 100.0, 0.0, 100.0, 0.1);
auto hide_46 = FILTER_ITEM_HIDE_RULE(L"画像を広げる", L"filter", Op::EQUAL, 1);
auto hide_47 = FILTER_ITEM_HIDE_RULE(L"広げる量", L"filter", Op::EQUAL, 1);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_quality = FILTER_ITEM_BUTTON(L"品質::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"品質"); }); });
#endif
auto group_ibg = FILTER_ITEM_GROUP(L"画像ベースグロー", false);
FILTER_ITEM_SELECT::ITEM ibg_source_list[] = {{L"このオブジェクト", 0}, {L"このオブジェクトの輪郭", -1}, {L"画像ファイル", 1}, {L"別のレイヤー", 2}, {nullptr, 0}};
auto ibg_source = FILTER_ITEM_SELECT(L"光の元", 0, ibg_source_list);
auto ibg_file = FILTER_ITEM_FILE(L"光の元::画像", L"", kImageFilter);
FILTER_ITEM_SELECT::ITEM ibg_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto ibg_ref = FILTER_ITEM_SELECT(L"光の元::レイヤーの指定", 0, ibg_ref_list);
auto ibg_layer = FILTER_ITEM_TRACK(L"光の元::レイヤー", -1.0, -100.0, 999.0, 1.0);
auto ibg_effects = FILTER_ITEM_CHECK(L"光の元::レイヤーの効果も使う", false);  // 1.9.0
FILTER_ITEM_SELECT::ITEM ibg_pos_list[] = {{L"中央に合わせる", 0}, {L"全体を覆う", 1}, {L"レイヤーの位置", 2}, {nullptr, 0}};
auto ibg_pos = FILTER_ITEM_SELECT(L"光の元::位置", 0, ibg_pos_list);
auto ibg_scale = FILTER_ITEM_TRACK(L"光の元::拡大率", 100.0, 1.0, 1000.0, 0.1);
FILTER_ITEM_SELECT::ITEM ibg_mix_list[] = {{L"置き換え", 1}, {L"乗算", 2}, {L"加算", 3}, {nullptr, 0}};
auto ibg_mix = FILTER_ITEM_SELECT(L"光の元::混ぜ方", 1, ibg_mix_list);
auto edge_width = FILTER_ITEM_TRACK(L"光の元::輪郭の太さ", 3.0, 0.5, 50.0, 0.1);
FILTER_ITEM_SELECT::ITEM edge_pos_list[] = {{L"内側", 0}, {L"中央", 1}, {L"外側", 2}, {nullptr, 0}};
auto edge_pos = FILTER_ITEM_SELECT(L"光の元::輪郭の位置", 1, edge_pos_list);
auto hide_48 = FILTER_ITEM_HIDE_RULE(L"光の元::画像", L"光の元", Op::NOT_EQUAL, 1);
auto hide_49 = FILTER_ITEM_HIDE_RULE(L"光の元::レイヤーの指定", L"光の元", Op::LESS, 2);
auto hide_50 = FILTER_ITEM_HIDE_RULE(L"光の元::レイヤー", L"光の元", Op::LESS, 2);
auto hide_97 = FILTER_ITEM_HIDE_RULE(L"光の元::レイヤーの効果も使う", L"光の元", Op::LESS, 2);
auto hide_51 = FILTER_ITEM_HIDE_RULE(L"光の元::位置", L"光の元", Op::LESS, 1);
auto hide_52 = FILTER_ITEM_HIDE_RULE(L"光の元::拡大率", L"光の元", Op::LESS, 1);
auto hide_53 = FILTER_ITEM_HIDE_RULE(L"光の元::混ぜ方", L"光の元", Op::EQUAL, 0);
auto hide_54 = FILTER_ITEM_HIDE_RULE(L"光の元::輪郭の太さ", L"光の元", Op::NOT_EQUAL, -1);
auto hide_55 = FILTER_ITEM_HIDE_RULE(L"光の元::輪郭の位置", L"光の元", Op::NOT_EQUAL, -1);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_ibg = FILTER_ITEM_BUTTON(L"画像ベースグロー::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"画像ベースグロー"); }); });
#endif
auto group_dirt = FILTER_ITEM_GROUP(L"レンズダート", false);
FILTER_ITEM_SELECT::ITEM dirt_mode_list[] = {{L"なし", 0}, {L"自動生成", 1}, {L"画像ファイル", 2}, {L"別のレイヤー", 3}, {nullptr, 0}};
auto dirt_mode = FILTER_ITEM_SELECT(L"レンズダート::種類", 0, dirt_mode_list);
auto dirt_file = FILTER_ITEM_FILE(L"レンズダート::画像", L"", kImageFilter);
// 1.9.0: 汚れを別のレイヤーから
FILTER_ITEM_SELECT::ITEM dirt_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto dirt_ref = FILTER_ITEM_SELECT(L"レンズダート::レイヤーの指定", 0, dirt_ref_list);
auto dirt_layer = FILTER_ITEM_TRACK(L"レンズダート::レイヤー", -1.0, -100.0, 999.0, 1.0);
auto dirt_effects = FILTER_ITEM_CHECK(L"レンズダート::レイヤーの効果も使う", true);
auto dirt_strength = FILTER_ITEM_TRACK(L"レンズダート::強さ", 1.0, 0.0, 10.0, 0.01);
auto dirt_scale = FILTER_ITEM_TRACK(L"レンズダート::拡大率", 100.0, 10.0, 1000.0, 0.1);
auto dirt_repeat = FILTER_ITEM_CHECK(L"レンズダート::端を繰り返す", false);  // 1.9.0
// 1.9.0: 100% (初期値) = 汚れは光の色になる、0% = 汚れの画像の色のまま (光の明るさだけを使う)
auto dirt_inherit = FILTER_ITEM_TRACK(L"レンズダート::光の色に染める", 100.0, 0.0, 100.0, 0.1);
// 1.9.0: 汚れが出る範囲 (汚れに掛ける光) だけの明るさの調整。汚れの画像そのものは変えない
auto dirt_range_exposure = FILTER_ITEM_TRACK(L"レンズダート::範囲の露出", 0.0, -10.0, 10.0, 0.01);
auto dirt_range_gamma = FILTER_ITEM_TRACK(L"レンズダート::範囲のガンマ", 1.0, 0.2, 5.0, 0.01);
auto dirt_seed = FILTER_ITEM_TRACK(L"レンズダート::シード", 0.0, 0.0, 999.0, 1.0);
auto dirt_twinkle = FILTER_ITEM_TRACK(L"レンズダート::瞬き", 0.0, 0.0, 100.0, 0.1);
auto dirt_twinkle_speed = FILTER_ITEM_TRACK(L"レンズダート::瞬きの速さ", 2.0, 0.1, 30.0, 0.01);
auto hide_56 = FILTER_ITEM_HIDE_RULE(L"レンズダート::画像", L"レンズダート::種類", Op::NOT_EQUAL, 2);
auto hide_57 = FILTER_ITEM_HIDE_RULE(L"レンズダート::強さ", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_58 = FILTER_ITEM_HIDE_RULE(L"レンズダート::拡大率", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_59 = FILTER_ITEM_HIDE_RULE(L"レンズダート::シード", L"レンズダート::種類", Op::NOT_EQUAL, 1);
auto hide_60 = FILTER_ITEM_HIDE_RULE(L"レンズダート::瞬き", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_61 = FILTER_ITEM_HIDE_RULE(L"レンズダート::瞬きの速さ", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_98 = FILTER_ITEM_HIDE_RULE(L"レンズダート::レイヤーの指定", L"レンズダート::種類", Op::NOT_EQUAL, 3);
auto hide_99 = FILTER_ITEM_HIDE_RULE(L"レンズダート::レイヤー", L"レンズダート::種類", Op::NOT_EQUAL, 3);
auto hide_100 = FILTER_ITEM_HIDE_RULE(L"レンズダート::レイヤーの効果も使う", L"レンズダート::種類", Op::NOT_EQUAL, 3);
auto hide_101 = FILTER_ITEM_HIDE_RULE(L"レンズダート::端を繰り返す", L"レンズダート::種類", Op::LESS, 2);
auto hide_102 = FILTER_ITEM_HIDE_RULE(L"レンズダート::光の色に染める", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_103 = FILTER_ITEM_HIDE_RULE(L"レンズダート::範囲の露出", L"レンズダート::種類", Op::EQUAL, 0);
auto hide_104 = FILTER_ITEM_HIDE_RULE(L"レンズダート::範囲のガンマ", L"レンズダート::種類", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_dirt = FILTER_ITEM_BUTTON(L"レンズダート::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"レンズダート"); }); });
#endif
auto group_flicker = FILTER_ITEM_GROUP(L"ちらつき", false);
FILTER_ITEM_SELECT::ITEM flicker_type_list[] = {{L"なし", 0}, {L"なめらか (炎・ろうそく)", 1}, {L"点滅 (ネオン管)", 2}, {nullptr, 0}};
auto flicker_type = FILTER_ITEM_SELECT(L"ちらつき::種類", 0, flicker_type_list);
auto flicker_strength = FILTER_ITEM_TRACK(L"ちらつき::強さ", 50.0, 0.0, 100.0, 0.1);
auto flicker_speed = FILTER_ITEM_TRACK(L"ちらつき::速さ", 8.0, 0.1, 60.0, 0.01);
auto flicker_seed = FILTER_ITEM_TRACK(L"ちらつき::シード", 0.0, 0.0, 999.0, 1.0);
auto flicker_source = FILTER_ITEM_CHECK(L"元画像もちらつかせる", false);
auto flicker_per_object = FILTER_ITEM_CHECK(L"個別オブジェクトごとに変える", true);
auto hide_62 = FILTER_ITEM_HIDE_RULE(L"ちらつき::強さ", L"ちらつき::種類", Op::EQUAL, 0);
auto hide_63 = FILTER_ITEM_HIDE_RULE(L"ちらつき::速さ", L"ちらつき::種類", Op::EQUAL, 0);
auto hide_64 = FILTER_ITEM_HIDE_RULE(L"ちらつき::シード", L"ちらつき::種類", Op::EQUAL, 0);
auto hide_65 = FILTER_ITEM_HIDE_RULE(L"元画像もちらつかせる", L"ちらつき::種類", Op::EQUAL, 0);
auto hide_66 = FILTER_ITEM_HIDE_RULE(L"個別オブジェクトごとに変える", L"ちらつき::種類", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_flicker = FILTER_ITEM_BUTTON(L"ちらつき::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"ちらつき"); }); });
#endif
auto group_twinkle = FILTER_ITEM_GROUP(L"瞬き", false);
auto twinkle_cell = FILTER_ITEM_TRACK(L"瞬き::細かさ", 64.0, 4.0, 2000.0, 0.1);
auto twinkle_seed = FILTER_ITEM_TRACK(L"瞬き::シード", 0.0, 0.0, 999.0, 1.0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_twinkle = FILTER_ITEM_BUTTON(L"瞬き::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"瞬き"); }); });
#endif
auto group_pmask = FILTER_ITEM_GROUP(L"位置マスク", false);
FILTER_ITEM_SELECT::ITEM pmask_shape_list[] = {{L"なし", 0}, {L"線形", 1}, {L"円形", 2}, {L"長方形", 3}, {nullptr, 0}};
auto pmask_shape = FILTER_ITEM_SELECT(L"位置マスク::形", 0, pmask_shape_list);
FILTER_ITEM_SELECT::ITEM pmask_target_list[] = {{L"出た光", 0}, {L"光の元", 1}, {nullptr, 0}};
auto pmask_target = FILTER_ITEM_SELECT(L"位置マスク::掛ける所", 0, pmask_target_list);
auto pmask_x = FILTER_ITEM_TRACK(L"位置マスク::X", 0.0, -10000.0, 10000.0, 0.1);
auto pmask_y = FILTER_ITEM_TRACK(L"位置マスク::Y", 0.0, -10000.0, 10000.0, 0.1);
auto pmask_w = FILTER_ITEM_TRACK(L"位置マスク::幅", 400.0, 1.0, 20000.0, 0.1);
auto pmask_h = FILTER_ITEM_TRACK(L"位置マスク::高さ", 400.0, 1.0, 20000.0, 0.1);
auto pmask_angle = FILTER_ITEM_TRACK(L"位置マスク::角度", 0.0, -360.0, 360.0, 0.01);
auto pmask_blur = FILTER_ITEM_TRACK(L"位置マスク::ぼかし", 100.0, 0.0, 5000.0, 0.1);
auto pmask_strength = FILTER_ITEM_TRACK(L"位置マスク::強さ", 100.0, 0.0, 100.0, 0.1);
auto pmask_invert = FILTER_ITEM_CHECK(L"位置マスク::反転", false);
auto hide_67 = FILTER_ITEM_HIDE_RULE(L"位置マスク::掛ける所", L"位置マスク::形", Op::EQUAL, 0);
auto hide_68 = FILTER_ITEM_HIDE_RULE(L"位置マスク::X", L"位置マスク::形", Op::EQUAL, 0);
auto hide_69 = FILTER_ITEM_HIDE_RULE(L"位置マスク::Y", L"位置マスク::形", Op::EQUAL, 0);
auto hide_70 = FILTER_ITEM_HIDE_RULE(L"位置マスク::幅", L"位置マスク::形", Op::LESS, 2);
auto hide_71 = FILTER_ITEM_HIDE_RULE(L"位置マスク::高さ", L"位置マスク::形", Op::LESS, 2);
auto hide_72 = FILTER_ITEM_HIDE_RULE(L"位置マスク::角度", L"位置マスク::形", Op::EQUAL, 0);
auto hide_73 = FILTER_ITEM_HIDE_RULE(L"位置マスク::ぼかし", L"位置マスク::形", Op::EQUAL, 0);
auto hide_74 = FILTER_ITEM_HIDE_RULE(L"位置マスク::強さ", L"位置マスク::形", Op::EQUAL, 0);
auto hide_75 = FILTER_ITEM_HIDE_RULE(L"位置マスク::反転", L"位置マスク::形", Op::EQUAL, 0);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_pmask = FILTER_ITEM_BUTTON(L"位置マスク::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"位置マスク"); }); });
#endif
auto group_output = FILTER_ITEM_GROUP(L"出力");
// 1.9.0: 絞りとレンズダートの確認用の表示
FILTER_ITEM_SELECT::ITEM view_list[] = {{L"最終結果", kFinal}, {L"グローのみ", kGlowOnly}, {L"グローの入力", kGlowInput}, {L"絞りの形", kIrisForm},
                                        {L"レンズダートのみ", kDirtOnly}, {L"レンズダートの画像", kDirtImage}, {L"レンズダートの範囲", kDirtRange},
                                        {nullptr, 0}};
auto view = FILTER_ITEM_SELECT(L"表示", 0, view_list);
auto source_opacity = FILTER_ITEM_TRACK(L"元画像の不透明度", 100.0, 0.0, 100.0, 0.1);
FILTER_ITEM_SELECT::ITEM light_range_list[] = {{L"両方", 0}, {L"外側だけ", 1}, {L"内側だけ", 2}, {nullptr, 0}};
auto light_range = FILTER_ITEM_SELECT(L"光の出る範囲", 0, light_range_list);
auto unmult = FILTER_ITEM_CHECK(L"アンマルチ", true);
// 値は glow.hlsl の tonemap の種類。フィルミックは ACES の近似。4 から後と強さは 1.9.0
FILTER_ITEM_SELECT::ITEM tonemap_list[] = {{L"なし", 0}, {L"ソフト", 1}, {L"フィルミック", 2}, {L"シネマ", 3}, {L"ラインハルト", 4},
                                           {L"ラインハルト 2", 5}, {L"ハブル", 6}, {L"AgX", 7}, {L"彩度を抑える", 8}, {nullptr, 0}};
auto tonemap = FILTER_ITEM_SELECT(L"トーンマッピング", 0, tonemap_list);
auto tonemap_strength = FILTER_ITEM_TRACK(L"トーンマッピングの強さ", 100.0, 0.0, 100.0, 0.1);
auto hide_105 = FILTER_ITEM_HIDE_RULE(L"トーンマッピングの強さ", L"トーンマッピング", Op::EQUAL, 0);
auto dither = FILTER_ITEM_CHECK(L"ディザ", true);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_output = FILTER_ITEM_BUTTON(L"出力::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"出力"); }); });
#endif
auto group_cs = FILTER_ITEM_GROUP(L"色空間", false);
FILTER_ITEM_SELECT::ITEM cs_input_list[] = {{L"sRGB", 0}, {L"Rec.709 (ガンマ 2.4)", 1}, {L"Display P3", 2}, {L"Rec.2020 (ガンマ 2.4)", 3}, {L"リニア (sRGB の原色)", 4}, {L"ガンマを指定", 6}, {L"変換しない (値のまま計算)", 5}, {nullptr, 0}};
auto cs_input = FILTER_ITEM_SELECT(L"色空間::入力", 0, cs_input_list);
auto cs_gamma = FILTER_ITEM_TRACK(L"色空間::ガンマ", 2.2, 1.0, 4.0, 0.01);  // 1.9.0
FILTER_ITEM_SELECT::ITEM cs_work_list[] = {{L"入力と同じ", 0}, {L"Rec.2020 (リニア)", 1}, {L"ACEScg (リニア)", 2}, {nullptr, 0}};
auto cs_work = FILTER_ITEM_SELECT(L"色空間::計算", 0, cs_work_list);
auto hide_76 = FILTER_ITEM_HIDE_RULE(L"色空間::計算", L"色空間::入力", Op::EQUAL, 5);
auto hide_106 = FILTER_ITEM_HIDE_RULE(L"色空間::ガンマ", L"色空間::入力", Op::NOT_EQUAL, 6);
#ifndef DEEPGLOW_NO_BUTTONS
auto reset_cs = FILTER_ITEM_BUTTON(L"色空間::初期値に戻す", [](EDIT_SECTION* e, OBJECT_HANDLE o, LPCWSTR ef, LPCWSTR) { guarded(L"ボタン", [&] { reset_group(e, o, ef, L"色空間"); }); });
#endif
auto group_diag = FILTER_ITEM_GROUP(L"診断", false);
auto diag_log = FILTER_ITEM_CHECK(L"診断::ログ", false);
auto measure_gpu = FILTER_ITEM_CHECK(L"GPU時間計測", false);
#ifndef DEEPGLOW_NO_BUTTONS
auto dump_settings = FILTER_ITEM_BUTTON(L"設定をログに出す", button<dump_settings_cb>);
#endif

// グループの並び (1.4.5 で変更): プリセット・グロー・入力・スタイル・画像ベースグロー・ちらつき・瞬き・アナモルフィック・
// レンズダート・光条・光芒・位置マスク・色空間・品質・出力・診断。値は名前で保存されるので、並びを変えても前の場面は開ける
void* items[] = {
    DG_PRESET(&group_preset) DG_PRESET(&preset_kind) DG_PRESET(&preset_file) DG_BUTTON(&preset_apply)
    DG_BUTTON(&preset_save) DG_PRESET(&hide_81)
    &group_glow, &glow_mode, &radius, &radius_r, &radius_g, &radius_b, &exposure, &reveal_amount, &falloff,
    &iris_shape, &iris_file, &iris_ref, &iris_layer, &iris_effects, &iris_source, &iris_blades, &iris_round, &iris_rotation, &iris_edge,
    &iris_count, &iris_spacing, &iris_detail, &blend_mode, &hide_1, &hide_77, &hide_78, &hide_79, &hide_80, &hide_83, &hide_84, &hide_88,
    &hide_89, &hide_90, &hide_91, &hide_107, &hide_108, &hide_109,
    DG_HIDE2(&hide_85) DG_HIDE2(&hide_86) DG_HIDE2(&hide_92) DG_HIDE2(&hide_93) DG_HIDE2(&hide_94) DG_HIDE2(&hide_95) DG_BUTTON(&reset_glow)
    &group_input, &threshold_mode, &threshold, &threshold_soft, &saturation_bias, &mask_mode, &mask_ref,
    &mask_layer, &mask_effects, &mask_pos, &mask_invert, &hide_2, &hide_3, &hide_4, &hide_5, &hide_96, DG_BUTTON(&reset_input)
    &group_style, &aspect, &angle, &ca_mode, &ca_strength, &ca_shift, &ca_angle, &hide_6, &hide_7, &hide_8,
    &tint_mode, &tint_color, &hide_9, &tint_inner, &tint_middle, &tint_outer, &tint_middle_pos, &hide_10, &hide_11,
    &hide_12, &hide_13, &tint_strength, &hide_14, DG_BUTTON(&reset_style)
    &group_ibg, &ibg_source, &ibg_file, &ibg_ref, &ibg_layer, &ibg_effects, &ibg_pos, &ibg_scale, &ibg_mix, &edge_width,
    &edge_pos, &hide_48, &hide_49, &hide_50, &hide_97, &hide_51, &hide_52, &hide_53, &hide_54, &hide_55, DG_BUTTON(&reset_ibg)
    &group_flicker, &flicker_type, &flicker_strength, &flicker_speed, &flicker_seed, &flicker_source,
    &flicker_per_object, &hide_62, &hide_63, &hide_64, &hide_65, &hide_66, DG_BUTTON(&reset_flicker)
    &group_twinkle, &twinkle_cell, &twinkle_seed, DG_BUTTON(&reset_twinkle)
    &group_streak, &streak_on, &streak_strength, &streak_length, &streak_thickness, &streak_angle, &streak_color_mode, &streak_color,
    &streak_threshold, &streak_twinkle, &streak_twinkle_speed, &hide_15, &hide_16, &hide_17, &hide_18, &hide_19,
    &hide_20, &hide_21, &hide_22, &hide_82, DG_HIDE2(&hide_87) DG_BUTTON(&reset_streak)
    &group_dirt, &dirt_mode, &dirt_file, &dirt_ref, &dirt_layer, &dirt_effects, &dirt_strength, &dirt_inherit, &dirt_range_exposure,
    &dirt_range_gamma, &dirt_scale, &dirt_repeat, &dirt_seed, &dirt_twinkle, &dirt_twinkle_speed, &hide_56, &hide_57, &hide_58, &hide_59,
    &hide_60, &hide_61, &hide_98, &hide_99, &hide_100, &hide_101, &hide_102, &hide_103, &hide_104, DG_BUTTON(&reset_dirt)
    &group_rays, &rays_on, &rays_count, &rays_strength, &rays_length, &rays_thickness, &rays_falloff, &rays_angle,
    &rays_short, &rays_color, &rays_threshold, &hide_23, &hide_24, &hide_25, &hide_26, &hide_27, &hide_28, &hide_29,
    &hide_30, &hide_31, &rays_twinkle, &rays_twinkle_speed, &hide_32, &hide_33, DG_BUTTON(&reset_rays)
    &group_shine, &shine_on, &shine_strength, &shine_length, &shine_decay, &shine_x, &shine_y, &shine_color,
    &shine_threshold, &shine_mura, &shine_mura_count, &shine_mura_speed, &shine_seed, &hide_34, &hide_35, &hide_36,
    &hide_37, &hide_38, &hide_39, &hide_40, &hide_41, &hide_42, &hide_43, &hide_44, DG_BUTTON(&reset_shine)
    &group_pmask, &pmask_shape, &pmask_target, &pmask_x, &pmask_y, &pmask_w, &pmask_h, &pmask_angle, &pmask_blur,
    &pmask_strength, &pmask_invert, &hide_67, &hide_68, &hide_69, &hide_70, &hide_71, &hide_72, &hide_73, &hide_74,
    &hide_75, DG_BUTTON(&reset_pmask)
    &group_cs, &cs_input, &cs_gamma, &cs_work, &hide_76, &hide_106, DG_BUTTON(&reset_cs)
    &group_quality, &blur_quality, &downsample, &upscale, &expand, &hide_45, &expand_amount, &hide_46, &hide_47,
    DG_BUTTON(&reset_quality)
    &group_output, &view, &source_opacity, &light_range, &unmult, &tonemap, &tonemap_strength, &hide_105, &dither,
    DG_BUTTON(&reset_output)
    &group_diag, &diag_log, &measure_gpu, DG_BUTTON(&dump_settings) nullptr};

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_FILTER,
    L"LuminousGlow",  // 1.7.0 で変えた (エフェクトの名前。前の版の場面は effect.name=Lumina Glow なので、この版では読めない)
    L"光効果",
    L"LuminousGlow for AviUtl2 version " DG_VERSION,
    items,
    func_proc_video,
    nullptr,  // 音声は扱わない
    nullptr,  // func_create (FLAG_USERDATA は使わない)
    nullptr,  // func_destroy
};

// 同じスレッドから入れ子に呼ばれても固まらないように recursive (別のレイヤーの画像を写すとき、そのレイヤーがシーンで、
// 中の LuminousGlow を本体が処理することがありうるため。値の退避は ItemValuesGuard。1.8.2)
std::recursive_mutex g_mutex;
std::unordered_map<std::int64_t, std::wstring> g_last_diag;  // エフェクトごとの前回の診断内容
deepglow::win::IrisImageCache g_iris_images;                  // 画像の形の絞り (1.8.0)
std::set<std::wstring> g_logged_errors;                       // 同じエラーは 1 回だけ出す

void log_error_once(const std::wstring& message) {
    if (g_logged_errors.insert(message).second) log_error(DG_LOG L"%ls", message.c_str());
}

//---------------------------------------------------------------------
//  ボタン (S9): プリセット・初期値に戻す・設定をログに出す。
//  本体の「設定項目の値を文字列で書く」機能 (エイリアスファイルと同じ書式) を使う。
//  書式は本体の版で違うことがあるので、今の値の書き方に合わせ、だめなら別の書き方も試す
//---------------------------------------------------------------------
struct Header {
    LPCWSTR type;
    LPCWSTR name;
};

struct ItemInfo {
    std::wstring key;    // 設定名 (保存に使われる名前)
    std::wstring type;   // track2 / check / color2 / select / file
    std::wstring group;  // 属するグループの名前
    double def = 0.0;    // 初期値 (トラックバー・チェック・選択・色のコード)
    double step = 1.0;
    const FILTER_ITEM_SELECT::ITEM* list = nullptr;
};

// 設定一覧を、本体が値を書き換える前 (読み込み時) に写しておく
std::vector<ItemInfo> snapshot_items() {
    std::vector<ItemInfo> out;
    std::wstring group;
    for (void** p = items; *p; ++p) {
        const auto* h = static_cast<const Header*>(*p);
        const std::wstring type = h->type;
        if (type == L"group") {
            group = h->name;
            continue;
        }
        ItemInfo info{h->name, type, group, 0.0, 1.0, nullptr};
        if (type == L"track2") {
            const auto* t = static_cast<const FILTER_ITEM_TRACK*>(*p);
            info.def = t->value;
            info.step = t->step;
        } else if (type == L"check") {
            info.def = static_cast<const FILTER_ITEM_CHECK*>(*p)->value ? 1.0 : 0.0;
        } else if (type == L"color2") {
            const auto* c = static_cast<const FILTER_ITEM_COLOR*>(*p);
            info.def = static_cast<double>((c->value.r << 16) | (c->value.g << 8) | c->value.b);
        } else if (type == L"select") {
            const auto* s = static_cast<const FILTER_ITEM_SELECT*>(*p);
            info.def = s->value;
            info.list = s->list;
        } else if (type != L"file") {
            continue;  // ボタン・非表示条件は値を持たない
        }
        out.push_back(std::move(info));
    }
    return out;
}
const std::vector<ItemInfo> g_items = snapshot_items();

#ifndef DEEPGLOW_NO_BUTTONS
const ItemInfo* find_item(const std::wstring& key) {
    for (const auto& i : g_items)
        if (i.key == key) return &i;
    return nullptr;
}

struct WriteResult {
    int ok = 0;  // 書けた (今の値と同じで書かなかったものも数える)
    std::vector<std::wstring> failed;
};

// 書きたい値。トラックバー・チェック・色・選択は number (選択は値、色は 0xRRGGBB)、ファイルは text
struct Target {
    double number = 0.0;
    std::wstring text;
    // 動きを付けたトラックバーの値 (自作プリセットのファイルにある「10.0,250.0,直線移動,0」の形。1.8.2)。
    // まずこれをそのまま書き、本体が受け付けなければ (その動きのスクリプトが無いなど) number = 始まりの値を書く
    std::string moving;
};

Target default_target(const ItemInfo& it) { return {it.def, L"", ""}; }

// プリセットの値の文字列 (トラックバー: 数, チェック: 0/1, 色: 16 進, 選択: 名前か値) → 書きたい値
Target preset_target(const ItemInfo& it, const std::wstring& value) {
    Target t = default_target(it);
    const std::string v8 = deepglow::to_utf8(value);
    double num = 0.0;
    if (it.type == L"track2") {
        if (deepglow::parse_number(v8, num)) {
            t.number = num;
        } else if (deepglow::parse_number(v8.substr(0, v8.find(',')), num)) {
            t.number = num;
            t.moving = v8;
        }
    } else if (it.type == L"check") {
        t.number = (v8 == "1" || v8 == "true") ? 1.0 : 0.0;
    } else if (it.type == L"color2") {
        unsigned rgb = 0;
        if (deepglow::parse_color(v8, rgb)) t.number = static_cast<double>(rgb);
    } else if (it.type == L"select") {
        for (auto* o = it.list; o && o->name; ++o)
            if (value == o->name || (deepglow::parse_number(v8, num) && static_cast<int>(num) == o->value)) t.number = o->value;
    } else {
        t.text = value;
    }
    return t;
}

// 1 項目を書く (1.4.0 と同じ): 今の値を読み、その書き方に合わせた文字列が今の値と同じなら書かない。
// ファイルはいつも書く。書けなければ代わりの書き方を試す
void write_item(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, const ItemInfo& it, const Target& target,
                WriteResult& r) {
    const char* cur_raw = edit->get_object_item_value ? edit->get_object_item_value(object, effect, it.key.c_str()) : nullptr;
    const std::string cur = cur_raw ? cur_raw : "";
    std::vector<std::string> tries;
    bool always = false;
    if (it.type == L"track2") {
        tries = deepglow::track_candidates(target.number, it.step, cur);
        if (!target.moving.empty()) tries.insert(tries.begin(), target.moving);
    } else if (it.type == L"check") {
        tries = deepglow::check_candidates(target.number != 0.0, cur);
    } else if (it.type == L"color2") {
        tries = deepglow::color_candidates(static_cast<unsigned>(target.number), cur);
    } else if (it.type == L"select") {
        const int sel = static_cast<int>(target.number);
        std::wstring name;
        for (auto* o = it.list; o && o->name; ++o)
            if (o->value == sel) name = o->name;
        tries = deepglow::select_candidates(sel, deepglow::to_utf8(name), cur);
    } else {
        tries = {deepglow::to_utf8(target.text)};
        always = true;
    }
    if (!always && tries.front() == cur) {
        ++r.ok;
        return;
    }
    for (const auto& t : tries) {
        if (edit->set_object_item_value && edit->set_object_item_value(object, effect, it.key.c_str(), t.c_str())) {
            ++r.ok;
            return;
        }
    }
    r.failed.push_back(it.key + L" (今の値: \"" + deepglow::from_utf8(cur) + L"\" / 書こうとした値: \"" +
                       deepglow::from_utf8(tries.front()) + L"\")");
}

void report(const std::wstring& what, const WriteResult& r) {
    if (r.failed.empty()) {
        log_info(DG_LOG L"%ls (%d 項目)", what.c_str(), r.ok);
        return;
    }
    std::wstring list;
    for (const auto& f : r.failed) list += (list.empty() ? L"" : L" / ") + f;
    log_warn(DG_LOG L"%ls: %d 項目は書けたが、%lu 項目は書けなかった: %ls", what.c_str(), r.ok,
             static_cast<unsigned long>(r.failed.size()), list.c_str());
}

void reset_group(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR group) {
    if (!edit || !object) return log_error(DG_LOG L"ボタン: 本体から編集の窓口を受け取れなかった");
    WriteResult r;
    for (const auto& it : g_items)
        if (it.group == group) write_item(edit, object, effect, it, default_target(it), r);
    report(std::wstring(L"「") + group + L"」を初期値に戻した", r);
}

// 本体の今の値 (文字列)。読めなければ空
std::string item_value(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, const wchar_t* key) {
    if (!edit->get_object_item_value) return "";
    const char* v = edit->get_object_item_value(object, effect, key);
    return v ? v : "";
}

// 自作プリセット (1.6.0、1.6.1 で保存先を選べるように): プリセット・診断のほかの項目を、今の値 (本体の書き方のまま) でファイルに書く。
// ボタンの呼び出しは本体の編集の最中なので、ここでは値を読むだけにし、保存の窓は呼び出しが終わってから出す (本体が固まらないように)
struct PendingSave {
    std::string data;
    std::size_t count = 0;
    HWND owner = nullptr;
};
PendingSave g_pending_save;      // メインスレッドだけで使う
std::wstring g_last_preset_dir;  // 前に保存したフォルダ (次の窓の初めの場所)

void ask_and_save_user_preset() {
    const PendingSave p = std::move(g_pending_save);
    g_pending_save = {};
    std::wstring dir = g_last_preset_dir;
    if (dir.empty()) dir = user_preset_folder();  // 初めはドキュメント\LuminousGlow\プリセット (無ければ作る)
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    local_time(y, mo, d, h, mi, s);
    std::wstring path, error;
    if (!ask_save_path(p.owner, dir, deepglow::user_preset_file_name(y, mo, d, h, mi, s), path, error)) {
        if (!error.empty()) log_error(DG_LOG L"設定の保存: %ls", error.c_str());
        return;  // キャンセル
    }
    if (!write_whole_file(path, p.data)) return log_error(DG_LOG L"設定の保存: ファイルを書けなかった (%ls)", path.c_str());
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) g_last_preset_dir = path.substr(0, slash);
    log_info(DG_LOG L"設定をプリセットに保存した (%lu 項目): %ls", static_cast<unsigned long>(p.count), path.c_str());
}

void finish_save_user_preset() { guarded(L"設定の保存", ask_and_save_user_preset); }

void save_user_preset(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object) return log_error(DG_LOG L"ボタン: 本体から編集の窓口を受け取れなかった");
    if (!edit->get_object_item_value) return log_error(DG_LOG L"設定の保存: 本体から設定の値を読めない");
    std::vector<deepglow::UserPresetEntry> entries;
    for (const auto& it : g_items) {
        if (!deepglow::user_preset_includes_group(it.group)) continue;
        if (const char* v = edit->get_object_item_value(object, effect, it.key.c_str())) entries.push_back({it.key, v});
    }
    g_pending_save = {deepglow::format_user_preset(entries, DG_VERSION), entries.size(), GetActiveWindow()};
    if (!run_after_current(finish_save_user_preset)) log_error(DG_LOG L"設定の保存: 保存の窓を出す準備ができなかった");
}

// 自作プリセットを読み込む: プリセット・診断のほかの項目を初期値にし、ファイルにある項目はその値にする
void apply_user_preset(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect) {
    std::wstring path = deepglow::from_utf8(item_value(edit, object, effect, L"プリセット::ファイル"));
    if (path.empty() && preset_file.value) path = preset_file.value;
    if (path.empty()) return log_warn(DG_LOG L"カスタムプリセット: 「ファイル」でプリセットのファイル (.lgpreset) を選んでください");
    std::string text;
    if (!read_whole_file(path, text)) return log_error(DG_LOG L"カスタムプリセット: ファイルを読めなかった (%ls)", path.c_str());
    std::vector<deepglow::UserPresetEntry> entries;
    if (!deepglow::parse_user_preset(text, entries))
        return log_error(DG_LOG L"カスタムプリセット: LuminousGlow のプリセットのファイルではない (%ls)", path.c_str());
    std::vector<Target> plan(g_items.size());
    std::vector<bool> use(g_items.size(), false);
    for (std::size_t i = 0; i < g_items.size(); ++i)
        if (deepglow::user_preset_includes_group(g_items[i].group)) {
            use[i] = true;
            plan[i] = default_target(g_items[i]);
        }
    int unknown = 0;
    for (const auto& e : entries) {
        bool found = false;
        for (std::size_t i = 0; i < g_items.size(); ++i)
            if (use[i] && g_items[i].key == e.key) {
                plan[i] = preset_target(g_items[i], deepglow::from_utf8(e.value));
                found = true;
            }
        if (!found) ++unknown;
    }
    WriteResult r;
    for (std::size_t i = 0; i < g_items.size(); ++i)
        if (use[i]) write_item(edit, object, effect, g_items[i], plan[i], r);
    const std::size_t slash = path.find_last_of(L"\\/");
    report(L"カスタムプリセット「" + (slash == std::wstring::npos ? path : path.substr(slash + 1)) + L"」を適用した", r);
    if (unknown > 0) log_info(DG_LOG L"カスタムプリセット: この版に無い項目 %d 個は飛ばした", unknown);
}

void apply_preset(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object) return log_error(DG_LOG L"ボタン: 本体から編集の窓口を受け取れなかった");
    const auto& list = deepglow::presets();
    // 種類: 本体の今の値が選択肢の値 ("0"〜) か名前と同じ文字列ならそれ。読めなければ項目の値 (ボタンの呼び出し時に更新されている)
    int index = preset_kind.value;
    if (edit->get_object_item_value) {
        if (const char* v = edit->get_object_item_value(object, effect, L"プリセット::種類")) {
            const std::string s8 = v;
            const std::wstring w = deepglow::from_utf8(s8);
            for (std::size_t i = 0; i < list.size(); ++i)
                if (s8 == std::to_string(i) || w == list[i].name) {
                    index = static_cast<int>(i);
                    break;
                }
            if (s8 == std::to_string(deepglow::kUserPresetValue) || w == kUserPresetName) index = deepglow::kUserPresetValue;
        }
    }
    if (index == deepglow::kUserPresetValue) return apply_user_preset(edit, object, effect);
    if (index < 0 || index >= static_cast<int>(list.size())) index = 0;
    const auto& preset = list[static_cast<std::size_t>(index)];
    // 見た目のグループと項目は初期値、プリセットにある項目はその値。項目の並び順に、変わる項目だけを書く (前のプリセットの値を残さない)
    std::vector<std::pair<const ItemInfo*, Target>> plan;
    auto set_target = [&](const ItemInfo& it, const Target& t) {
        for (auto& [p, v] : plan)
            if (p == &it) return void(v = t);
        plan.emplace_back(&it, t);
    };
    for (const auto& it : g_items) {
        bool reset = false;
        for (const wchar_t* g : deepglow::preset_reset_groups()) reset = reset || it.group == g;
        for (const wchar_t* k : deepglow::preset_reset_items()) reset = reset || it.key == k;
        if (reset) set_target(it, default_target(it));
    }
    for (const auto& pv : preset.values)
        if (const ItemInfo* it = find_item(pv.key)) set_target(*it, preset_target(*it, pv.value));
    WriteResult r;
    for (const auto& it : g_items)
        for (const auto& [p, t] : plan)
            if (p == &it) write_item(edit, object, effect, it, t, r);
    report(std::wstring(L"プリセット「") + preset.name + L"」を適用した", r);
}

// 設定をログに出す (1.4.0 と同じ): このオブジェクトのエイリアス (保存される形) を 1 行ずつ出す
void dump_settings_cb(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object || !edit->get_object_alias) return;
    const char* alias = edit->get_object_alias(object);
    const std::wstring text = deepglow::from_utf8(alias ? alias : "");
    log_info(DG_LOG L"設定 (effect=%ls) ここから", effect ? effect : L"");
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t nl = text.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = text.size();
        std::wstring line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty()) log_info(L"  %ls", line.c_str());
        pos = nl + 1;
    }
    log_info(DG_LOG L"設定 ここまで");
}
#endif

//---------------------------------------------------------------------
//  フィルタ処理
//---------------------------------------------------------------------
int g_depth = 0;            // 描画の呼び出しの深さ (1 = 普通、2 以上 = 入れ子)
std::uint64_t g_calls = 0;  // 描画が呼ばれた回数
std::uint64_t g_effect_copies = 0;  // 別のレイヤーを、付けた効果も反映して写した回数 (1.9.0)

// 別のレイヤーの画像を写す間、設定項目の値を守る (1.8.2)。そのレイヤーがシーンで、中で LuminousGlow を使っていると、
// 写している最中に本体がこの DLL の描画を呼び、項目の値 (この DLL に 1 組だけある) を書き換えることがありうる。
// 呼ばれていたら、自分の値に戻す
class ItemValuesGuard {
public:
    ItemValuesGuard() : calls_(g_calls) {
        for (void** p = items; *p; ++p) {
            const std::wstring type = static_cast<const Header*>(*p)->type;
            Saved v{*p, type, 0.0, 0, L""};
            if (type == L"track2") v.number = static_cast<FILTER_ITEM_TRACK*>(*p)->value;
            else if (type == L"check") v.code = static_cast<FILTER_ITEM_CHECK*>(*p)->value ? 1 : 0;
            else if (type == L"color2") v.code = static_cast<FILTER_ITEM_COLOR*>(*p)->value.code;
            else if (type == L"select") v.code = static_cast<FILTER_ITEM_SELECT*>(*p)->value;
            else if (type == L"file") v.text = static_cast<FILTER_ITEM_FILE*>(*p)->value ? static_cast<FILTER_ITEM_FILE*>(*p)->value : L"";
            else continue;
            saved_.push_back(std::move(v));
        }
    }
    ~ItemValuesGuard() {
        if (g_calls == calls_) return;
        static std::unordered_map<const void*, std::wstring> texts;  // 項目が指す文字列の置き場 (次に本体が書くまで使う)
        guarded(L"項目の値を戻す", [&] {
            for (auto& v : saved_) {
                if (v.type == L"track2") static_cast<FILTER_ITEM_TRACK*>(v.item)->value = v.number;
                else if (v.type == L"check") static_cast<FILTER_ITEM_CHECK*>(v.item)->value = v.code != 0;
                else if (v.type == L"color2") static_cast<FILTER_ITEM_COLOR*>(v.item)->value.code = v.code;
                else if (v.type == L"select") static_cast<FILTER_ITEM_SELECT*>(v.item)->value = v.code;
                else static_cast<FILTER_ITEM_FILE*>(v.item)->value = (texts[v.item] = std::move(v.text)).c_str();
            }
        });
    }
    ItemValuesGuard(const ItemValuesGuard&) = delete;
    ItemValuesGuard& operator=(const ItemValuesGuard&) = delete;

private:
    struct Saved {
        void* item;
        std::wstring type;
        double number;
        int code;
        std::wstring text;
    };
    std::uint64_t calls_;
    std::vector<Saved> saved_;
};

// 前と違うときだけ、診断の内容をログに出す。kind = 内容の種類 (エフェクトの番号と組にして覚える)
void log_if_changed(FILTER_PROC_VIDEO* video, std::int64_t kind, const std::wstring& text) {
    auto& last = g_last_diag[video->object->effect_id ^ kind];
    if (last == text) return;
    last = text;
    log_info(DG_LOG L"%ls", text.c_str());
}

// 絞りを細かい段で計算したとき (1.10.0) の、段と FFT の大きさ
void log_fine_if_changed(FILTER_PROC_VIDEO* video, const deepglow::IrisFine& f) {
    wchar_t buf[300] = L"絞りの解像度: 自動の細かさ";
    if (f.enabled)
        std::swprintf(buf, 300, L"絞りの解像度: %ls=%d %dx%d FFT=%dx%d 光の元=%dx%d 光の範囲=%dx%d", f.canvas ? L"キャンバス 段" : L"段", f.level,
                      f.size.width, f.size.height, f.plan.nx, f.plan.ny, f.source.x1 - f.source.x0, f.source.y1 - f.source.y0,
                      f.out.x1 - f.out.x0, f.out.y1 - f.out.y0);
    log_if_changed(video, 0x66696e65LL, buf);
}

// 種別・大きさ・段数・余白
void log_diag_if_changed(FILTER_PROC_VIDEO* video, ID3D11Texture2D* src, bool is_filter, const deepglow::GlowPlan& plan) {
    wchar_t buf[900];
    std::swprintf(buf, 900,
                  L"種別=%ls 元画像=%ls 余白=左右%d 上下%d → %dx%d | グロー: 作業空間=%dx%d 読み取り×%d 段数=%lu 開始段=%d | "
                  L"筋: 作業空間=%dx%d 読み取り×%d 段数=%lu | 光条: 線=%lu | 半径=%.1f | 絞り: 段=%d FFT=%dx%d 帯=%lu",
                  is_filter ? L"フィルタオブジェクト" : L"オブジェクト", desc_text(src).c_str(), plan.margin.x, plan.margin.y, plan.canvas.width,
                  plan.canvas.height, plan.main.warp.work.width, plan.main.warp.work.height, plan.main.warp.taps,
                  static_cast<unsigned long>(plan.main.weights.size()), plan.main.start_level,
                  plan.streak.warp.work.width, plan.streak.warp.work.height,
                  plan.streak.warp.taps, static_cast<unsigned long>(plan.streak.weights.size()),
                  static_cast<unsigned long>(plan.rays.size()), radius.value, plan.iris.enabled ? plan.iris.level : -1,
                  plan.iris.nx, plan.iris.ny, static_cast<unsigned long>(plan.iris.bands.size()));
    log_if_changed(video, 0, buf);
}

deepglow::ObjectPose pose_of(FILTER_PROC_VIDEO* video, OBJECT_HANDLE handle) {
    deepglow::ObjectPose pose;
    OBJECT_IMAGE_PARAM ip{};
    if (video->get_output_image_param && video->get_output_image_param(handle, 0.0, &ip, sizeof(ip))) {
        pose.x = ip.x;
        pose.y = ip.y;
        pose.sx = ip.sx;
        pose.sy = ip.sy;
        pose.rz = ip.rz;
    }
    return pose;
}

// レイヤーに付けた効果も反映して写す間、鍵 (g_mutex) を外す (1.9.0)。その効果に LuminousGlow があると本体がこの DLL の描画を呼ぶので、
// 別のスレッドで呼ばれても、待ち合って固まらないように
class MutexRelease {
public:
    MutexRelease() { g_mutex.unlock(); }
    ~MutexRelease() { g_mutex.lock(); }
    MutexRelease(const MutexRelease&) = delete;
    MutexRelease& operator=(const MutexRelease&) = delete;
};

// 本体の画像リソースに画像を写して返す (src = L"image:パス" / L"layer:番号" / L"layer:番号+")。使えなければ null と note。
// 参照を持つので、本体がリソースを作り直しても、描き終わるまで消えない
ComPtr<ID3D11Texture2D> fetch_resource(FILTER_PROC_VIDEO* video, const wchar_t* name, const std::wstring& src, deepglow::Size& size,
                                       std::wstring& note) {
    if (!video->copy_image_resource || !video->get_image_resource_texture2d) return note = L"本体に画像リソースの機能が無い", nullptr;
    // 入れ子に呼ばれたときは、外側の処理が使う名前と分ける
    const std::wstring dst = std::wstring(L"resource:") + name + (g_depth > 1 ? std::to_wstring(g_depth) : L"");
    {
        std::optional<ItemValuesGuard> keep;
        std::optional<MutexRelease> open;
        if (src.starts_with(L"layer:")) keep.emplace();
        if (src.ends_with(L"+")) {
            ++g_effect_copies;
            open.emplace();
        }
        const bool copied = video->copy_image_resource(dst.c_str(), src.c_str());
        open.reset();
        if (!copied) return note = src + L" を読めない", nullptr;
    }
    ComPtr<ID3D11Texture2D> tex = video->get_image_resource_texture2d(dst.c_str());
    if (!tex) return note = src + L" の画像を取れない", nullptr;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    size = {static_cast<int>(d.Width), static_cast<int>(d.Height)};
    return tex;
}

// 別のレイヤー (本体の番号) の画像を写して返す。effects = そのレイヤーに付けたフィルタ効果も反映する (1.9.0。番号のあとの +)。
// 自分のレイヤーと、入れ子に呼ばれたときは反映しない (効果の中からこの効果がまた呼ばれて、終わらなくなるため)
ComPtr<ID3D11Texture2D> fetch_layer(FILTER_PROC_VIDEO* video, const wchar_t* name, int layer, bool effects, deepglow::Size& size,
                                    std::wstring& note) {
    const std::wstring src = L"layer:" + std::to_wstring(layer);
    if (effects && g_depth <= 1 && layer != video->object->effect_layer) {
        if (auto tex = fetch_resource(video, name, src + L"+", size, note)) return tex;
        note.clear();  // 本体の版によっては使えないかもしれないので、効果なしで読み直す
    }
    return fetch_resource(video, name, src, size, note);
}

// 入力マスクの画像を本体の画像リソースに写し、置き方を決める。使えなければ null
ComPtr<ID3D11Texture2D> fetch_mask(FILTER_PROC_VIDEO* video, bool is_filter, deepglow::Size canvas, deepglow::MaskMap& map,
                                   std::wstring& note) {
    const int value = static_cast<int>(std::lround(mask_layer.value));
    // 相対は自分のオブジェクトのレイヤーから (本体の番号のまま足す)。番号は画面の表示 (1 から) を本体の番号 (0 から) に直す
    const int layer = mask_ref.value == 0 ? video->object->effect_layer + value : value - 1;
    if (layer < 0) return note = L"マスクのレイヤーが範囲外", nullptr;
    deepglow::Size size;
    ComPtr<ID3D11Texture2D> tex = fetch_layer(video, L"deepglow2_mask", layer, mask_effects.value, size, note);
    if (!tex) return note = L"マスクのレイヤー " + std::to_wstring(layer) + L" に画像が無い (" + note + L")", nullptr;
    deepglow::MaskPlacement placement;
    if (mask_pos.value == 1) {
        // レイヤーの位置: マスクのオブジェクトと自分の位置・拡大率・回転の差 (フィルタオブジェクトは画面が基準)
        const OBJECT_HANDLE handle = video->get_image_object ? video->get_image_object(layer, 0.0) : nullptr;
        const deepglow::ObjectPose self = is_filter ? deepglow::ObjectPose{} : pose_of(video, nullptr);
        if (handle) placement = deepglow::relative_placement(self, pose_of(video, handle));
    }
    map = deepglow::make_mask_map(canvas, size, placement);
    note = L"マスク=本体のレイヤー" + std::to_wstring(layer) + L" (" + std::to_wstring(size.width) + L"x" +
           std::to_wstring(size.height) + L") 自分=本体のレイヤー" + std::to_wstring(video->object->effect_layer);
    return tex;
}

// 相対 / レイヤー番号 → 本体のレイヤー番号 (画面の表示 − 1。S4 の実機で確認済み)
int resolve_layer(FILTER_PROC_VIDEO* video, int ref_mode, double value) {
    const int v = static_cast<int>(std::lround(value));
    return ref_mode == 0 ? video->object->effect_layer + v : v - 1;
}

// 8bit の色 (FILTER_ITEM_COLOR) → 計算のリニア
deepglow::Rgb color_of(const deepglow::ColorSpace& cs, const FILTER_ITEM_COLOR& item) {
    const auto v = item.value;
    return deepglow::cs_color8(cs, v.r, v.g, v.b);
}

void set_color(float out[3], const deepglow::Rgb& c, double k) {
    out[0] = static_cast<float>(c.r * k);
    out[1] = static_cast<float>(c.g * k);
    out[2] = static_cast<float>(c.b * k);
}

void process_video(FILTER_PROC_VIDEO* video) {
    const bool is_filter = video->object->is_filter_object();
    // S1 の実機確認で、フィルタオブジェクトでも object 画像 = 画面全体と確認済み
    ComPtr<ID3D11Texture2D> src = video->get_image_texture2d ? video->get_image_texture2d() : nullptr;
    if (!src) return log_error_once(L"get_image_texture2d() が null");
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    const deepglow::Size src_size{static_cast<int>(sd.Width), static_cast<int>(sd.Height)};
    const double time = video->object->time;
    const int obj_index = std::max(video->object->index, 0);
    const std::uint64_t effect_copies = g_effect_copies;

    // 色空間 (S11)
    const auto cs = deepglow::make_color_space(static_cast<deepglow::InputSpace>(std::clamp(cs_input.value, 0, 6)),
                                               static_cast<deepglow::WorkSpace>(std::clamp(cs_work.value, 0, 2)), cs_gamma.value);
    const auto to_linear = [&](double t) { return static_cast<float>(deepglow::cs_decode(cs, t)); };

    deepglow::GlowSettings settings;
    settings.radius = radius.value;
    settings.falloff = falloff.value;
    settings.mode = glow_mode.value == 1   ? deepglow::GlowMode::Gaussian
                    : glow_mode.value == 2 ? deepglow::GlowMode::Iris
                                           : deepglow::GlowMode::Exponential;
    settings.iris.blades = static_cast<int>(std::lround(iris_blades.value));
    settings.iris.roundness = iris_round.value / 100.0;
    settings.iris.rotation_deg = iris_rotation.value;
    settings.iris.edge = iris_edge.value / 100.0;
    settings.iris.count = static_cast<int>(std::lround(std::clamp(iris_count.value, 0.0, static_cast<double>(deepglow::kIrisMaxSteps))));
    settings.iris.spacing = iris_spacing.value / 100.0;
    settings.iris.detail = static_cast<deepglow::IrisDetail>(std::clamp(iris_detail.value, 0, 2));
    // 画像の形 (1.8.0)・別のレイヤーの形 (1.9.0)。使えなければ多角形で描く
    deepglow::win::IrisImage iris_image;
    if (settings.mode == deepglow::GlowMode::Iris && iris_shape.value != 0) {
        const auto from = static_cast<deepglow::IrisMaskSource>(std::clamp(iris_source.value, 0, 2));
        std::wstring note;
        if (iris_shape.value == 1) {
            const std::wstring path = iris_file.value ? iris_file.value : L"";
            const auto fetch = [&](const std::wstring& p, std::wstring& why) {
                deepglow::Size size;
                return fetch_resource(video, L"deepglow2_iris", L"image:" + p, size, why);
            };
            if (!path.empty()) iris_image = g_iris_images.get(path, from, settings.iris.roundness, fetch, note);
            if (!note.empty()) log_error_once(L"絞りの形の画像: " + note);
        } else {
            const int layer = resolve_layer(video, iris_ref.value, iris_layer.value);
            deepglow::Size size;
            ComPtr<ID3D11Texture2D> tex;
            if (layer >= 0) tex = fetch_layer(video, L"deepglow2_iris", layer, iris_effects.value, size, note);
            else note = L"レイヤーが範囲外";
            if (tex) iris_image = g_iris_images.get_layer(tex.Get(), size, from, settings.iris.roundness, note);
            if (!note.empty()) log_error_once(L"絞りの形のレイヤー: " + note);
        }
        if (iris_image.shape) settings.iris.image_reach = iris_image.shape->reach;
    }
    settings.aspect = aspect.value;
    settings.angle_deg = angle.value;
    settings.quality = static_cast<deepglow::Quality>(std::clamp(blur_quality.value, 0, 2));
    settings.downsample = std::clamp(downsample.value, 0, 3);
    settings.expand = expand.value;
    settings.expand_amount = expand_amount.value / 100.0;
    settings.streak.enabled = streak_on.value;
    settings.streak.length = streak_length.value;
    settings.streak.thickness = streak_thickness.value;
    settings.streak.angle_deg = streak_angle.value;
    settings.streak.gain = std::exp2(streak_strength.value + exposure.value);
    settings.rays.enabled = rays_on.value;
    settings.rays.count = rays_count.value;
    settings.rays.length = rays_length.value;
    settings.rays.thickness = rays_thickness.value;
    settings.rays.falloff = rays_falloff.value;
    settings.rays.angle_deg = rays_angle.value;
    settings.rays.short_ratio = rays_short.value / 100.0;
    settings.rays.gain = std::exp2(rays_strength.value + exposure.value);
    settings.shine.enabled = shine_on.value;
    settings.shine.length = shine_length.value / 100.0;
    settings.shine.cx = shine_x.value;
    settings.shine.cy = shine_y.value;
    settings.rgb_radius = {radius_r.value, radius_g.value, radius_b.value};
    if (ca_mode.value == kCaRadius) settings.ca_radius = ca_strength.value / 100.0;
    const int tint = std::clamp(tint_mode.value, 0, 5);
    settings.tint.color = color_of(cs, tint_color);
    settings.tint.strength = tint_strength.value;
    if (tint == 1) settings.tint.mode = deepglow::TintMode::Multiply;
    if (tint == 4) {
        settings.tint.mode = deepglow::TintMode::Multicolor;
        settings.tint.gradient.push_back({0.0, color_of(cs, tint_inner)});
        settings.tint.gradient.push_back({std::clamp(tint_middle_pos.value, 0.0, 1.0), color_of(cs, tint_middle)});
        settings.tint.gradient.push_back({1.0, color_of(cs, tint_outer)});
    }
    settings.view_input = view.value == kGlowInput;

    // 色収差 (ずらし)
    ChromaticShift ca;
    if ((ca_mode.value == kCaShiftRadial || ca_mode.value == kCaShiftParallel) && ca_shift.value > 0.0) {
        ca.enabled = true;
        ca.parallel = ca_mode.value == kCaShiftParallel;
        if (ca.parallel) {
            const double th = ca_angle.value * 3.14159265358979323846 / 180.0;
            ca.dx = static_cast<float>(ca_shift.value * std::cos(th));
            ca.dy = static_cast<float>(ca_shift.value * std::sin(th));
        } else {
            // 放射状: 元画像の角 (中心から対角線の半分) で「色収差のずれ」px ずれる
            const double half_diag = 0.5 * std::hypot(static_cast<double>(src_size.width), static_cast<double>(src_size.height));
            ca.radial = static_cast<float>(ca_shift.value / std::max(half_diag, 1.0));
        }
    }
    // 余白を決めるためだけに使う値 (1.8.2)
    settings.hints.cut = deepglow::same_code_light(cs, deepglow::kCutLight);
    settings.hints.gain = std::exp2(exposure.value);
    if (tint == 2) settings.hints.gain *= deepglow::overlay_boost(cs, settings.tint.color, tint_strength.value);
    if (tint == 3) settings.hints.gain *= deepglow::colorize_boost(cs, settings.tint.color, tint_strength.value);
    if (tint == 5) settings.hints.gain *= deepglow::softlight_boost(cs, settings.tint.color, tint_strength.value);
    if (dirt_mode.value != 0)
        settings.hints.dirt = deepglow::dirt_boost(dirt_strength.value, dirt_range_exposure.value, dirt_range_gamma.value, settings.hints.cut);
    settings.hints.shift_x = ca.dx;
    settings.hints.shift_y = ca.dy;
    settings.hints.shift_radial = ca.radial;
    if (ibg_source.value == -1) settings.hints.source_out = edge_width.value + 2.0;
    settings.hints.source_anywhere = ibg_source.value > 0 && ibg_mix.value != 2;
    auto plan = deepglow::make_glow_plan(settings, src_size, !is_filter);
    if (diag_log.value) log_diag_if_changed(video, src.Get(), is_filter, plan);
    const deepglow::Size canvas = plan.canvas;
    const float ccx = static_cast<float>(canvas.width) * 0.5f, ccy = static_cast<float>(canvas.height) * 0.5f;

    // 出現 (S13)・ちらつき (S10)
    const auto rv = deepglow::reveal(reveal_amount.value / 100.0, threshold.value, threshold_soft.value);
    const double fl_seed = flicker_seed.value + (flicker_per_object.value ? obj_index * 1000.0 : 0.0);
    const double flicker = deepglow::flicker_gain(static_cast<deepglow::FlickerType>(std::clamp(flicker_type.value, 0, 2)),
                                                  flicker_strength.value / 100.0, flicker_speed.value, fl_seed, time);
    const double light_gain = rv.gain * flicker;

    const bool glow_only = view.value == kGlowOnly || view.value == kDirtOnly;
    const bool view_input = view.value == kGlowInput;
    const bool view_dirt = view.value == kDirtImage;  // 汚れの画像を見るだけなので、光は要らない (1.9.0)
    if (view.value == kDirtRange || view.value == kDirtOnly) {  // 汚れに関わる光だけ作る
        plan.streak = {};
        plan.rays.clear();
    }
    const float opacity = static_cast<float>(std::clamp(source_opacity.value / 100.0, 0.0, 1.0));
    const bool source_flicker = flicker_source.value && flicker_type.value != 0 && flicker_strength.value > 0.0;
    // 光が無く、元画像の不透明度も 100% なら何もしない (1.4.0 と同じ。このとき元画像はちらつかせない)
    if (plan.main.empty() && plan.streak.empty() && plan.rays.empty() && !shine_on.value && view.value == kFinal &&
        opacity >= 1.0f)
        return;
    // 光の強さが 0 の間 (出現 0 など) は、光を作る重い処理と、そのための画像の取り込みを省く。大きさは変えない (1.8.2)
    const bool dark = (!(light_gain > 0.0) && !view_input) || view_dirt;
    if (dark) deepglow::clear_light(plan);
    const bool shine_active = shine_on.value && !dark && view.value != kDirtRange && view.value != kDirtOnly;

    Pipeline& gpu = pipeline();
    // 広げた後の本体の画像 (余白が無ければ元画像と同じ) を書き込み先にする
    const auto make_dst = [&] {
        ComPtr<ID3D11Texture2D> dst = src;
        if (plan.margin.x > 0 || plan.margin.y > 0) {
            video->set_image_data(nullptr, canvas.width, canvas.height);
            dst = video->get_image_texture2d();
        }
        return dst;
    };
    // レイヤーの効果も使ったとき (1.9.0): 写している間に本体が別の絵を描いているので、自分の画像をもう 1 度もらう
    const auto refresh_src = [&] {
        if (g_effect_copies == effect_copies) return;
        if (ComPtr<ID3D11Texture2D> again = video->get_image_texture2d()) src = again;
    };
    if (view.value == kIrisForm && settings.mode == deepglow::GlowMode::Iris) {
        // 表示「絞りの形」(1.9.0)
        refresh_src();
        std::wstring error;
        if (!gpu.draw_iris_form(make_dst().Get(), deepglow::iris_form(settings.iris), iris_image.shape.get(), iris_image.id, cs, error))
            log_error_once(error);
        return;
    }
    GlowPassParams gp;
    gp.plan = plan;
    gp.iris_shape = iris_image.shape.get();
    gp.iris_shape_id = iris_image.id;
    // 作業用テクスチャの持ち主 = 描くオブジェクト・このエフェクト・個別オブジェクトの番号 (S17)。
    // 光が無い間は別の持ち主にして、光っているときに使うものを手放さない (手放すと、光り直すたびに作り直しになる。1.8.2)
    const auto effect_id = video->object->effect_id;
    gp.owner = deepglow::pool_owner_key(video->object->id, dark ? ~effect_id : effect_id, video->object->index);
    gp.cs = cs;
    gp.threshold = static_cast<float>(rv.threshold);
    gp.threshold_soft = static_cast<float>(threshold_soft.value);
    gp.threshold_mode = std::clamp(threshold_mode.value, 0, 2);
    gp.saturation_bias = static_cast<float>(saturation_bias.value);
    gp.ca = ca;
    gp.wide = dirt_mode.value != 0 || view.value == kDirtRange;
    // 光の元: 輪郭 (S13) / 画像ベースグロー (S7)
    ComPtr<ID3D11Texture2D> ibg_tex, mask_tex, dirt_tex;  // 描き終わるまで持っておく
    if (dark) {
        // 光の元は要らない
    } else if (ibg_source.value == -1) {
        gp.edge = true;
        gp.edge_width = static_cast<float>(edge_width.value);
        gp.edge_pos = std::clamp(edge_pos.value, 0, 2);
        gp.ibg_mode = std::clamp(ibg_mix.value, 1, 3);
    } else if (ibg_source.value != 0) {
        std::wstring note;
        deepglow::Size isz;
        int layer = -1;
        if (ibg_source.value == 1) {
            const std::wstring path = ibg_file.value ? ibg_file.value : L"";
            if (!path.empty()) ibg_tex = fetch_resource(video, L"deepglow2_ibg", L"image:" + path, isz, note);
        } else {
            layer = resolve_layer(video, ibg_ref.value, ibg_layer.value);
            if (layer >= 0) ibg_tex = fetch_layer(video, L"deepglow2_ibg", layer, ibg_effects.value, isz, note);
        }
        if (ibg_tex) {
            deepglow::MaskPlacement pl;
            if (ibg_pos.value == 2 && layer >= 0) {
                const OBJECT_HANDLE h = video->get_image_object ? video->get_image_object(layer, 0.0) : nullptr;
                const deepglow::ObjectPose self = is_filter ? deepglow::ObjectPose{} : pose_of(video, nullptr);
                if (h) pl = deepglow::relative_placement(self, pose_of(video, h));
            } else {
                pl = deepglow::fit_placement(plan.base_canvas, isz, ibg_pos.value == 1 ? deepglow::ImageFit::Cover : deepglow::ImageFit::Center,
                                             ibg_scale.value / 100.0);
            }
            gp.ibg = ibg_tex.Get();
            gp.ibg_mode = std::clamp(ibg_mix.value, 1, 3);
            gp.ibg_map = deepglow::make_mask_map(canvas, isz, pl);
        } else if (!note.empty()) {
            log_error_once(L"画像ベースグロー: " + note);
        }
    }
    std::wstring mask_note;
    if (mask_mode.value != 0 && !dark) {
        mask_tex = fetch_mask(video, is_filter, canvas, gp.mask_map, mask_note);
        gp.mask = mask_tex.Get();
        gp.mask_luma = mask_mode.value == 2;
        gp.mask_invert = mask_invert.value;
        if (!gp.mask) log_error_once(L"入力マスク: " + mask_note);
        if (diag_log.value) log_if_changed(video, 0x6d61736bLL, L"入力マスク: " + mask_note);
    }
    // レンズダート。別のレイヤー (1.9.0) は、写す間に中でこの効果が呼ばれることがあるので、必ず prepare より前に写す
    CompositeParams cp;
    if (dark && !view_dirt) {
        // 光が無いので、汚れも光らない
    } else if (dirt_mode.value == 1) {
        cp.dirt_mode = 1;
        cp.dirt_seed = static_cast<float>(dirt_seed.value);
        // いちばん大きい粒の間隔: キャンバス (1.8.1 の余白のもの) の短い辺の 1/4 × 拡大率
        cp.dirt_size = static_cast<float>(std::min(plan.base_canvas.width, plan.base_canvas.height) * 0.25 * dirt_scale.value / 100.0);
    } else if (dirt_mode.value != 0) {
        std::wstring note;
        deepglow::Size dsz;
        if (dirt_mode.value == 2) {
            const std::wstring path = dirt_file.value ? dirt_file.value : L"";
            if (!path.empty()) dirt_tex = fetch_resource(video, L"deepglow2_dirt", L"image:" + path, dsz, note);
        } else {
            const int layer = resolve_layer(video, dirt_ref.value, dirt_layer.value);
            if (layer >= 0) dirt_tex = fetch_layer(video, L"deepglow2_dirt", layer, dirt_effects.value, dsz, note);
            else note = L"レイヤーが範囲外";
        }
        if (dirt_tex) {
            cp.dirt_mode = 2;
            cp.dirt = dirt_tex.Get();
            cp.dirt_map = deepglow::make_mask_map(
                canvas, dsz, deepglow::fit_placement(plan.base_canvas, dsz, deepglow::ImageFit::Cover, dirt_scale.value / 100.0));
        } else if (!note.empty()) {
            log_error_once(L"レンズダート: " + note);
        }
    }
    cp.dirt_strength = static_cast<float>(dirt_strength.value);
    cp.dirt_twinkle = {static_cast<float>(dirt_twinkle.value / 100.0), static_cast<float>(dirt_twinkle_speed.value)};
    cp.dirt_inherit = static_cast<float>(dirt_inherit.value / 100.0);
    cp.dirt_range_gain = static_cast<float>(std::exp2(dirt_range_exposure.value));
    cp.dirt_range_gamma = static_cast<float>(dirt_range_gamma.value);
    cp.dirt_repeat = dirt_repeat.value;
    refresh_src();
    // 筋・光条の追加のしきい値と瞬き (S11)。しきい値は入力の値で指定 → 計算のリニアで比べる
    gp.streak_threshold = to_linear(streak_threshold.value);
    gp.rays_threshold = to_linear(rays_threshold.value);
    gp.streak_twinkle = {static_cast<float>(streak_twinkle.value / 100.0), static_cast<float>(streak_twinkle_speed.value)};
    gp.rays_twinkle = {static_cast<float>(rays_twinkle.value / 100.0), static_cast<float>(rays_twinkle_speed.value)};
    gp.twinkle.cell = static_cast<float>(twinkle_cell.value);
    gp.twinkle.seed = static_cast<float>(twinkle_seed.value + obj_index * 1000.0);  // 個別オブジェクトは 1 つずつ変える
    gp.twinkle.time = static_cast<float>(time);
    gp.twinkle.shift_x = static_cast<float>(plan.base_margin - plan.margin.x);
    gp.twinkle.shift_y = static_cast<float>(plan.base_margin - plan.margin.y);
    // 光芒 (S13): 中心はキャンバスの中心 (= オブジェクト / 画面の中心) + X / Y
    if (shine_active) {
        gp.shine = true;
        gp.shine_cx = ccx + static_cast<float>(shine_x.value);
        gp.shine_cy = ccy + static_cast<float>(shine_y.value);
        gp.shine_threshold = to_linear(shine_threshold.value);
        gp.shine_passes = deepglow::shine_passes(shine_length.value / 100.0, shine_decay.value);
        gp.shine_div = blur_quality.value == 0 ? 4 : 2;
    }
    // 位置マスク (S10)
    GpuPositionMask pm;
    pm.shape = std::clamp(pmask_shape.value, 0, 3);
    if (pm.shape != 0) {
        const double th = pmask_angle.value * 3.14159265358979323846 / 180.0;
        pm.invert = pmask_invert.value;
        pm.on_source = pmask_target.value == 1;
        pm.a[0] = ccx + static_cast<float>(pmask_x.value);
        pm.a[1] = ccy + static_cast<float>(pmask_y.value);
        pm.a[2] = static_cast<float>(std::cos(th));
        pm.a[3] = static_cast<float>(std::sin(th));
        pm.b[0] = static_cast<float>(pmask_w.value * 0.5);
        pm.b[1] = static_cast<float>(pmask_h.value * 0.5);
        pm.b[2] = static_cast<float>(pmask_blur.value);
        pm.b[3] = static_cast<float>(pmask_strength.value / 100.0);
    }
    gp.pmask = pm;
    gp.measure = measure_gpu.value;
    std::wstring error;
    const bool prepared = gpu.prepare(src.Get(), gp, error);
    if (!gpu.notice().empty()) log_error_once(gpu.notice());  // 絞りを指数で代わりに描いた、など (1.5.0)
    if (!prepared) return log_error_once(error);
    if (diag_log.value && plan.iris_detail != deepglow::IrisDetail::Auto) log_fine_if_changed(video, gpu.fine());
    const ComPtr<ID3D11Texture2D> dst = make_dst();
    const double exposure_k = std::exp2(exposure.value);
    cp.gain = static_cast<float>(exposure_k * light_gain);
    cp.glow_only = glow_only;
    cp.view_input = view_input;
    cp.blend = std::clamp(blend_mode.value, 0, 2);
    cp.source_opacity = opacity;
    cp.unmult = unmult.value;
    cp.tonemap = std::clamp(tonemap.value, 0, 8);
    cp.tonemap_strength = static_cast<float>(tonemap_strength.value / 100.0);
    if (view_dirt || view.value == kDirtRange || view.value == kDirtOnly) cp.show = view.value;
    cp.dither = dither.value;
    cp.range = std::clamp(light_range.value, 0, 2);
    cp.flicker_source = source_flicker;
    cp.source_flicker = static_cast<float>(flicker);
    cp.pmask = pm;
    cp.blocky = plan.main.start_level > 0 && upscale.value == 1;
    if (tint == 2 || tint == 3 || tint == 5) {
        // オーバーレイ・カラー化・ソフトライト (1.9.0) は合成のときに光全体へ
        cp.tint_mode = tint == 2 ? 1 : (tint == 3 ? 2 : 3);
        set_color(cp.tint, settings.tint.color, 1.0);
        cp.tint[3] = static_cast<float>(std::clamp(tint_strength.value, 0.0, 1.0));
    }
    // 筋・光条・光芒の色 × 強さ × 露出 × 出現・ちらつき (強さと露出は足してから 2 の累乗。1.4.0 と同じ丸めになる)
    // 元画像 (1.7.0) は白 = 光の色をそのまま使う
    const deepglow::Rgb streak_rgb = streak_color_mode.value == 1 ? deepglow::cs_color8(cs, 255, 255, 255) : color_of(cs, streak_color);
    set_color(cp.streak_color, streak_rgb, std::exp2(streak_strength.value + exposure.value) * light_gain);
    set_color(cp.rays_color, color_of(cs, rays_color), std::exp2(rays_strength.value + exposure.value) * light_gain);
    if (shine_active) {
        set_color(cp.shine_color, color_of(cs, shine_color), 2.0 * std::exp2(shine_strength.value + exposure.value) * light_gain);
        cp.shine_mura = static_cast<float>(shine_mura.value / 100.0);
        cp.shine_mura_count = static_cast<float>(shine_mura_count.value);
        cp.shine_mura_time = static_cast<float>(time * shine_mura_speed.value);
        cp.shine_seed = static_cast<float>(shine_seed.value);
    }
    error.clear();
    const bool drawn = gpu.present(dst.Get(), cp, error);
    if (!error.empty()) log_error_once(error);  // 描けても、レンズダートの画像だけ読めなかったときは入る
    if (!drawn) return;
    std::wstring timing;
    if (measure_gpu.value && gpu.timer().report(60, timing)) {
        log_info(DG_LOG L"GPU時間 %ls | %dx%d 段数=%lu 状態退避=%ls 作業用テクスチャ=%lu 枚 %.1f MB", timing.c_str(), canvas.width,
                 canvas.height, static_cast<unsigned long>(plan.main.weights.size()),
                 gpu.guard_mode() == GuardMode::Swap ? L"Swap" : L"Manual", static_cast<unsigned long>(gpu.pool().count()),
                 static_cast<double>(gpu.pool().bytes()) / (1024.0 * 1024.0));
    }
}

// 本体から呼ばれる描画の入口。失敗しても true を返す (false だと、後ろのフィルタと出力まで止まる)
bool func_proc_video(FILTER_PROC_VIDEO* video) {
    if (!video || !video->object) return true;
    guarded(L"描画", [&] {
        std::scoped_lock lock(g_mutex);
        struct Depth {
            Depth() {
                ++g_calls;
                ++g_depth;
            }
            ~Depth() { --g_depth; }
        } depth;
        process_video(video);
    });
    return true;
}

}  // namespace

//---------------------------------------------------------------------
//  公開関数
//---------------------------------------------------------------------
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { set_logger(logger); }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    log_info(DG_LOG L"version " DG_VERSION L" を読み込みました (本体 version=%lu)", static_cast<unsigned long>(version));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
    cancel_after_current();  // 保存の窓を待っているタイマーが、DLL を外したあとに呼ばれないように (1.8.2)
    guarded(L"終了", [] {
        std::scoped_lock lock(g_mutex);
        pipeline().release();
    });
}

EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
