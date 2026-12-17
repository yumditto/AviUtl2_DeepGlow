//----------------------------------------------------------------------------------
//  DeepGlow2 for AviUtl ExEdit2  (S7: レンズダート・画像ベースグロー)
//
//  オブジェクトのフィルタ効果としても、フィルタオブジェクト (画面全体) としても使う。
//  オブジェクトのときは、光が切れないよう半径に合わせて画像を広げる (余白)。
//  処理は GPU (gpu/pipeline) で、計画 (段数・重み・余白) は core の make_glow_plan で決める。
//----------------------------------------------------------------------------------
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

#include "aviutl2_sdk.hpp"
#include "deepglow/glow_plan.hpp"
#include "deepglow/mask.hpp"
#include "deepglow/plan.hpp"
#include "gpu/pipeline.hpp"
#include "log.hpp"

using namespace deepglow::win;

namespace {

bool func_proc_video(FILTER_PROC_VIDEO* video);

//---------------------------------------------------------------------
//  設定項目 (名前は保存に使われるので、出した後は変えない。グループは AE の Deep Glow 2 に合わせる)
//---------------------------------------------------------------------
enum View { kFinal = 0, kGlowOnly = 1, kGlowInput = 2 };
using Op = FILTER_ITEM_HIDE_RULE::OPERATOR;

auto group_glow = FILTER_ITEM_GROUP(L"グロー");
FILTER_ITEM_SELECT::ITEM mode_list[] = {{L"指数 (物理的)", 0}, {L"ガウス", 1}, {nullptr, 0}};
auto glow_mode = FILTER_ITEM_SELECT(L"グローの種類", 0, mode_list);
auto radius = FILTER_ITEM_TRACK(L"半径", 100.0, 0.0, 3000.0, 0.1);
auto exposure = FILTER_ITEM_TRACK(L"露出", 0.0, -10.0, 10.0, 0.01);
auto falloff = FILTER_ITEM_TRACK(L"減衰", 2.0, 0.5, 4.0, 0.01);
// R/G/B の半径倍率: 色ごとに光の広がりを変える
// ※ S5 でトラックバーグループ (FILTER_ITEM_TRACK_GROUP) にしたら本体が起動時に落ちたので、普通のトラックバー 3 つにする
auto radius_r = FILTER_ITEM_TRACK(L"半径の倍率R", 1.0, 0.0, 4.0, 0.001);
auto radius_g = FILTER_ITEM_TRACK(L"半径の倍率G", 1.0, 0.0, 4.0, 0.001);
auto radius_b = FILTER_ITEM_TRACK(L"半径の倍率B", 1.0, 0.0, 4.0, 0.001);
// 合成モード (S6。S2〜S5 の「出力」は「合成モード」と下の「表示」に分けた)
FILTER_ITEM_SELECT::ITEM blend_list[] = {{L"加算", 0}, {L"スクリーン", 1}, {L"比較(明)", 2}, {nullptr, 0}};
auto blend_mode = FILTER_ITEM_SELECT(L"合成モード", 0, blend_list);
auto hide_falloff = FILTER_ITEM_HIDE_RULE(L"減衰", L"グローの種類", Op::NOT_EQUAL, 0);

auto group_input = FILTER_ITEM_GROUP(L"入力");
FILTER_ITEM_SELECT::ITEM threshold_mode_list[] = {{L"最大成分", 0}, {L"輝度", 1}, {L"RGBごと", 2}, {nullptr, 0}};
auto threshold_mode = FILTER_ITEM_SELECT(L"しきい値の種類", 0, threshold_mode_list);
auto threshold = FILTER_ITEM_TRACK(L"しきい値", 0.0, 0.0, 1.0, 0.001);
auto threshold_soft = FILTER_ITEM_TRACK(L"しきい値の幅", 0.25, 0.0, 1.0, 0.001);
auto saturation_bias = FILTER_ITEM_TRACK(L"彩度の偏り", 0.0, -1.0, 1.0, 0.001);
// 入力マスク: 他のレイヤーの画像のアルファ / 輝度で、光らせる所を限定する
FILTER_ITEM_SELECT::ITEM mask_list[] = {{L"なし", 0}, {L"アルファ", 1}, {L"輝度", 2}, {nullptr, 0}};
auto mask_mode = FILTER_ITEM_SELECT(L"入力マスク", 0, mask_list);
FILTER_ITEM_SELECT::ITEM mask_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto mask_ref = FILTER_ITEM_SELECT(L"マスクのレイヤーの指定", 0, mask_ref_list);
auto mask_layer = FILTER_ITEM_TRACK(L"マスクのレイヤー", -1.0, -100.0, 999.0, 1.0);
FILTER_ITEM_SELECT::ITEM mask_pos_list[] = {{L"中央に合わせる", 0}, {L"レイヤーの位置", 1}, {nullptr, 0}};
auto mask_pos = FILTER_ITEM_SELECT(L"マスクの位置", 0, mask_pos_list);
auto mask_invert = FILTER_ITEM_CHECK(L"マスクを反転", false);
auto hide_m1 = FILTER_ITEM_HIDE_RULE(L"マスクのレイヤーの指定", L"入力マスク", Op::EQUAL, 0);
auto hide_m2 = FILTER_ITEM_HIDE_RULE(L"マスクのレイヤー", L"入力マスク", Op::EQUAL, 0);
auto hide_m3 = FILTER_ITEM_HIDE_RULE(L"マスクの位置", L"入力マスク", Op::EQUAL, 0);
auto hide_m4 = FILTER_ITEM_HIDE_RULE(L"マスクを反転", L"入力マスク", Op::EQUAL, 0);

auto group_style = FILTER_ITEM_GROUP(L"スタイル");
FILTER_ITEM_SELECT::ITEM gamma_list[] = {{L"自動 (リニアで計算)", 0}, {L"オフ", 1}, {nullptr, 0}};
auto gamma = FILTER_ITEM_SELECT(L"ガンマ補正", 0, gamma_list);
auto aspect = FILTER_ITEM_TRACK(L"縦横比", 1.0, 0.0, 2.0, 0.001);
auto angle = FILTER_ITEM_TRACK(L"角度", 0.0, -360.0, 360.0, 0.01);
// 色収差: 生成した光だけにかかる (元画像はそのまま)。Deep Glow 2 と同じく 2 つの仕組み
//   半径 (True)  : 色ごとに光の広がる半径を変える (R は大きく、B は小さく)。白い光でも層ごとに色が分かれる (指数向き)
//   ずらし       : 光の R / B の位置をずらす (放射状 / 平行)。一般的なレンズの色収差に近い (Iris 型)。
//                  芯はずらさず外側の層ほど大きくずらすので、文字は読みやすいまま光のフチだけが虹色になる
enum CaMode { kCaNone = 0, kCaRadius = 1, kCaShiftRadial = 2, kCaShiftParallel = 3 };
FILTER_ITEM_SELECT::ITEM ca_list[] = {{L"なし", kCaNone},
                                      {L"半径 (True)", kCaRadius},
                                      {L"ずらし (放射状)", kCaShiftRadial},
                                      {L"ずらし (平行)", kCaShiftParallel},
                                      {nullptr, 0}};
auto ca_mode = FILTER_ITEM_SELECT(L"色収差", kCaNone, ca_list);
auto ca_strength = FILTER_ITEM_TRACK(L"色収差の強さ", 30.0, 0.0, 200.0, 0.1);  // 半径: %
auto ca_shift = FILTER_ITEM_TRACK(L"色収差のずれ", 10.0, 0.0, 200.0, 0.1);     // ずらし: px
auto ca_angle = FILTER_ITEM_TRACK(L"色収差の角度", 0.0, -360.0, 360.0, 0.01);
auto hide_ca1 = FILTER_ITEM_HIDE_RULE(L"色収差の強さ", L"色収差", Op::NOT_EQUAL, kCaRadius);
auto hide_ca2 = FILTER_ITEM_HIDE_RULE(L"色収差のずれ", L"色収差", Op::LESS, kCaShiftRadial);
auto hide_ca3 = FILTER_ITEM_HIDE_RULE(L"色収差の角度", L"色収差", Op::NOT_EQUAL, kCaShiftParallel);
// ティント: 乗算・マルチカラーは段 (芯 → 外側) ごとの色、オーバーレイ・カラー化は光全体にかける
FILTER_ITEM_SELECT::ITEM tint_list[] = {{L"なし", 0},       {L"乗算", 1},         {L"オーバーレイ", 2},
                                        {L"カラー化", 3},   {L"マルチカラー", 4}, {nullptr, 0}};
auto tint_mode = FILTER_ITEM_SELECT(L"ティント", 0, tint_list);
auto tint_color = FILTER_ITEM_COLOR(L"ティントの色", 0, PIXEL_RGBA::FROM_CODE(0xff9a3c));
// 1 つの項目に非表示条件は 1 つだけ (S5 で 2 つ付けた版は本体が起動時に落ちた原因の候補)
auto hide_t1 = FILTER_ITEM_HIDE_RULE(L"ティントの色", L"ティント", Op::GREATER, 3);  // マルチカラーでは使わない
#ifdef DEEPGLOW_PROBE_COLORLIST
// 確認用: 色リスト (FILTER_ITEM_COLOR_LIST) を本体が読めるか
auto tint_gradient = FILTER_ITEM_COLOR_LIST<8>(L"ティントのグラデーション", FILTER_ITEM_COLOR_LIST_FLAG::USE_POSITION,
                                               PIXEL_RGBA::FROM_CODE(0xffffff), PIXEL_RGBA::FROM_CODE(0xffb040),
                                               PIXEL_RGBA::FROM_CODE(0xff3010));
const bool g_gradient_positions = [] {
    tint_gradient.value[0].position = 0;
    tint_gradient.value[1].position = 5000;
    tint_gradient.value[2].position = 10000;
    return true;
}();
auto hide_t3 = FILTER_ITEM_HIDE_RULE(L"ティントのグラデーション", L"ティント", Op::NOT_EQUAL, 4);
#else
// マルチカラーは 芯 → 中間 → 外側 の 3 色 (色リストは本体の版によって読めないことがあるため使わない)
auto tint_inner = FILTER_ITEM_COLOR(L"芯の色", 0, PIXEL_RGBA::FROM_CODE(0xffffff));
auto tint_middle = FILTER_ITEM_COLOR(L"中間の色", 0, PIXEL_RGBA::FROM_CODE(0xffb040));
auto tint_outer = FILTER_ITEM_COLOR(L"外側の色", 0, PIXEL_RGBA::FROM_CODE(0xff3010));
auto tint_middle_pos = FILTER_ITEM_TRACK(L"中間の位置", 0.5, 0.0, 1.0, 0.001);
auto hide_g1 = FILTER_ITEM_HIDE_RULE(L"芯の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_g2 = FILTER_ITEM_HIDE_RULE(L"中間の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_g3 = FILTER_ITEM_HIDE_RULE(L"外側の色", L"ティント", Op::NOT_EQUAL, 4);
auto hide_g4 = FILTER_ITEM_HIDE_RULE(L"中間の位置", L"ティント", Op::NOT_EQUAL, 4);
#endif
auto tint_strength = FILTER_ITEM_TRACK(L"ティントの強さ", 1.0, 0.0, 1.0, 0.001);
auto hide_t4 = FILTER_ITEM_HIDE_RULE(L"ティントの強さ", L"ティント", Op::EQUAL, 0);

// アナモルフィックの筋: 丸いグローとは別に、細長い光を色付きで足す
auto group_streak = FILTER_ITEM_GROUP(L"アナモルフィック", false);
auto streak_on = FILTER_ITEM_CHECK(L"筋を出す", false);
auto streak_strength = FILTER_ITEM_TRACK(L"筋の強さ", 0.0, -10.0, 10.0, 0.01);
auto streak_length = FILTER_ITEM_TRACK(L"筋の長さ", 3.0, 0.1, 20.0, 0.01);
auto streak_thickness = FILTER_ITEM_TRACK(L"筋の太さ", 0.35, 0.0, 1.0, 0.001);
auto streak_angle = FILTER_ITEM_TRACK(L"筋の角度", 0.0, -360.0, 360.0, 0.01);
auto streak_color = FILTER_ITEM_COLOR(L"筋の色", 0, PIXEL_RGBA::FROM_CODE(0x4a8cff));
auto streak_threshold = FILTER_ITEM_TRACK(L"筋のしきい値", 0.5, 0.0, 1.0, 0.001);
auto hide_s1 = FILTER_ITEM_HIDE_RULE(L"筋の強さ", L"筋を出す", Op::EQUAL, 0);
auto hide_s2 = FILTER_ITEM_HIDE_RULE(L"筋の長さ", L"筋を出す", Op::EQUAL, 0);
auto hide_s3 = FILTER_ITEM_HIDE_RULE(L"筋の太さ", L"筋を出す", Op::EQUAL, 0);
auto hide_s4 = FILTER_ITEM_HIDE_RULE(L"筋の角度", L"筋を出す", Op::EQUAL, 0);
auto hide_s5 = FILTER_ITEM_HIDE_RULE(L"筋の色", L"筋を出す", Op::EQUAL, 0);
auto hide_s6 = FILTER_ITEM_HIDE_RULE(L"筋のしきい値", L"筋を出す", Op::EQUAL, 0);

auto group_quality = FILTER_ITEM_GROUP(L"品質", false);
FILTER_ITEM_SELECT::ITEM quality_list[] = {{L"低", 0}, {L"標準", 1}, {L"高", 2}, {nullptr, 0}};
auto blur_quality = FILTER_ITEM_SELECT(L"ぼかしの品質", 1, quality_list);
FILTER_ITEM_SELECT::ITEM downsample_list[] = {{L"なし", 0}, {L"1/2", 1}, {L"1/4", 2}, {L"1/8", 3}, {nullptr, 0}};
auto downsample = FILTER_ITEM_SELECT(L"ダウンサンプリング", 0, downsample_list);
FILTER_ITEM_SELECT::ITEM upscale_list[] = {{L"なめらか", 0}, {L"ブロック", 1}, {nullptr, 0}};
auto upscale = FILTER_ITEM_SELECT(L"拡大の補間", 0, upscale_list);
auto expand = FILTER_ITEM_CHECK(L"画像を広げる", true);
auto hide_upscale = FILTER_ITEM_HIDE_RULE(L"拡大の補間", L"ダウンサンプリング", Op::EQUAL, 0);
// 画像を広げられるのはオブジェクトのときだけ (フィルタオブジェクトは画像サイズを変えられない)
auto hide_expand = FILTER_ITEM_HIDE_RULE(L"画像を広げる", L"filter", Op::EQUAL, 1);

// 画像ベースグロー (S7): 光の元を別の画像 (画像ファイル / 別のレイヤー) にする・掛ける・足す
constexpr wchar_t kImageFilter[] =
    L"画像 (*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff\0すべて (*.*)\0*.*\0";
auto group_ibg = FILTER_ITEM_GROUP(L"画像ベースグロー", false);
FILTER_ITEM_SELECT::ITEM ibg_src_list[] = {{L"このオブジェクト", 0}, {L"画像ファイル", 1}, {L"別のレイヤー", 2}, {nullptr, 0}};
auto ibg_source = FILTER_ITEM_SELECT(L"光の元", 0, ibg_src_list);
auto ibg_file = FILTER_ITEM_FILE(L"光の元の画像", L"", kImageFilter);
FILTER_ITEM_SELECT::ITEM ibg_ref_list[] = {{L"相対 (-1 = 1つ上)", 0}, {L"レイヤー番号", 1}, {nullptr, 0}};
auto ibg_ref = FILTER_ITEM_SELECT(L"光の元のレイヤーの指定", 0, ibg_ref_list);
auto ibg_layer = FILTER_ITEM_TRACK(L"光の元のレイヤー", -1.0, -100.0, 999.0, 1.0);
FILTER_ITEM_SELECT::ITEM ibg_pos_list[] = {{L"中央に合わせる", 0}, {L"全体を覆う", 1}, {L"レイヤーの位置", 2}, {nullptr, 0}};
auto ibg_pos = FILTER_ITEM_SELECT(L"光の元の位置", 0, ibg_pos_list);
auto ibg_scale = FILTER_ITEM_TRACK(L"光の元の拡大率", 100.0, 1.0, 1000.0, 0.1);
FILTER_ITEM_SELECT::ITEM ibg_mix_list[] = {{L"置き換え", 1}, {L"乗算", 2}, {L"加算", 3}, {nullptr, 0}};
auto ibg_mix = FILTER_ITEM_SELECT(L"光の元の混ぜ方", 1, ibg_mix_list);
auto hide_i1 = FILTER_ITEM_HIDE_RULE(L"光の元の画像", L"光の元", Op::NOT_EQUAL, 1);
auto hide_i2 = FILTER_ITEM_HIDE_RULE(L"光の元のレイヤーの指定", L"光の元", Op::LESS, 2);
auto hide_i3 = FILTER_ITEM_HIDE_RULE(L"光の元のレイヤー", L"光の元", Op::LESS, 2);
auto hide_i4 = FILTER_ITEM_HIDE_RULE(L"光の元の位置", L"光の元", Op::EQUAL, 0);
auto hide_i5 = FILTER_ITEM_HIDE_RULE(L"光の元の拡大率", L"光の元", Op::EQUAL, 0);
auto hide_i6 = FILTER_ITEM_HIDE_RULE(L"光の元の混ぜ方", L"光の元", Op::EQUAL, 0);

// レンズダート (S7): 広い光にレンズの汚れの模様を掛けて足す
auto group_dirt = FILTER_ITEM_GROUP(L"レンズダート", false);
FILTER_ITEM_SELECT::ITEM dirt_list[] = {{L"なし", 0}, {L"自動生成", 1}, {L"画像ファイル", 2}, {nullptr, 0}};
auto dirt_mode = FILTER_ITEM_SELECT(L"レンズダート", 0, dirt_list);
auto dirt_file = FILTER_ITEM_FILE(L"ダートの画像", L"", kImageFilter);
auto dirt_strength = FILTER_ITEM_TRACK(L"ダートの強さ", 1.0, 0.0, 10.0, 0.01);
auto dirt_scale = FILTER_ITEM_TRACK(L"ダートの拡大率", 100.0, 10.0, 1000.0, 0.1);
auto dirt_seed = FILTER_ITEM_TRACK(L"ダートの種", 0.0, 0.0, 999.0, 1.0);
auto hide_d1 = FILTER_ITEM_HIDE_RULE(L"ダートの画像", L"レンズダート", Op::NOT_EQUAL, 2);
auto hide_d2 = FILTER_ITEM_HIDE_RULE(L"ダートの強さ", L"レンズダート", Op::EQUAL, 0);
auto hide_d3 = FILTER_ITEM_HIDE_RULE(L"ダートの拡大率", L"レンズダート", Op::EQUAL, 0);
auto hide_d4 = FILTER_ITEM_HIDE_RULE(L"ダートの種", L"レンズダート", Op::NOT_EQUAL, 1);

// 出力 (S6): Deep Glow 2 の View / Source Opacity / Unmult と、トーンマッピング・ディザ
auto group_output = FILTER_ITEM_GROUP(L"出力");
FILTER_ITEM_SELECT::ITEM view_list[] = {{L"最終結果", kFinal}, {L"グローのみ", kGlowOnly}, {L"グローの入力", kGlowInput}, {nullptr, 0}};
auto view = FILTER_ITEM_SELECT(L"表示", kFinal, view_list);
auto source_opacity = FILTER_ITEM_TRACK(L"元画像の不透明度", 100.0, 0.0, 100.0, 0.1);
auto unmult = FILTER_ITEM_CHECK(L"アンマルチ", true);
FILTER_ITEM_SELECT::ITEM tonemap_list[] = {{L"なし", 0}, {L"ソフト", 1}, {L"フィルミック", 2}, {L"シネマ", 3}, {nullptr, 0}};
auto tonemap = FILTER_ITEM_SELECT(L"トーンマッピング", 0, tonemap_list);
auto dither = FILTER_ITEM_CHECK(L"ディザ", true);

auto group_diag = FILTER_ITEM_GROUP(L"診断", false);
auto diag_log = FILTER_ITEM_CHECK(L"診断ログ", false);
auto measure_gpu = FILTER_ITEM_CHECK(L"GPU時間計測", false);

void* items[] = {&group_glow,    &glow_mode,   &radius,       &radius_r,     &radius_g,    &radius_b,    &exposure,    &falloff,     &blend_mode,
                 &hide_falloff,  &group_input, &threshold_mode, &threshold, &threshold_soft, &saturation_bias,
                 &mask_mode,     &mask_ref,    &mask_layer,   &mask_pos,     &mask_invert, &hide_m1,
                 &hide_m2,       &hide_m3,     &hide_m4,      &group_style,  &gamma,       &aspect,
                 &angle,         &ca_mode,     &ca_strength,  &ca_shift,     &ca_angle,    &hide_ca1,
                 &hide_ca2,      &hide_ca3,
                 &tint_mode,     &tint_color,  &hide_t1,
#ifdef DEEPGLOW_PROBE_COLORLIST
                 &tint_gradient, &hide_t3,
#else
                 &tint_inner,    &tint_middle, &tint_outer,   &tint_middle_pos, &hide_g1,   &hide_g2,
                 &hide_g3,       &hide_g4,
#endif
                 &tint_strength, &hide_t4,         &group_streak, &streak_on,   &streak_strength, &streak_length, &streak_thickness,
                 &streak_angle,  &streak_color, &streak_threshold, &hide_s1,     &hide_s2,      &hide_s3,
                 &hide_s4,       &hide_s5,     &hide_s6,      &group_quality, &blur_quality, &downsample,   &upscale,     &expand,
                 &hide_upscale,  &hide_expand,
                 &group_ibg,     &ibg_source,  &ibg_file,     &ibg_ref,      &ibg_layer,   &ibg_pos,
                 &ibg_scale,     &ibg_mix,     &hide_i1,      &hide_i2,      &hide_i3,     &hide_i4,
                 &hide_i5,       &hide_i6,
                 &group_dirt,    &dirt_mode,   &dirt_file,    &dirt_strength, &dirt_scale, &dirt_seed,
                 &hide_d1,       &hide_d2,     &hide_d3,      &hide_d4,      &group_output, &view,         &source_opacity, &unmult,   &tonemap,
                 &dither,        &group_diag,  &diag_log,     &measure_gpu, nullptr};

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_FILTER,
    L"DeepGlow2",
    L"光",
    L"DeepGlow2 for AviUtl2 version 0.6.0 (S7: レンズダート・画像ベースグロー)",
    items,
    func_proc_video,
    nullptr,  // 音声は扱わない
    nullptr,  // func_create (FLAG_USERDATA は使わない)
    nullptr,  // func_destroy
};

std::mutex g_mutex;
std::unordered_map<std::int64_t, std::wstring> g_last_diag;  // エフェクトごとの前回の診断内容
std::set<std::wstring> g_logged_errors;                       // 同じエラーは 1 回だけ出す

void log_error_once(const std::wstring& message) {
    if (g_logged_errors.insert(message).second) log_error(L"[DeepGlow2] %ls", message.c_str());
}

// 状態が変わったときだけ、種別・大きさ・段数・余白をログに出す
void log_diag_if_changed(FILTER_PROC_VIDEO* video, ID3D11Texture2D* src, bool is_filter,
                         const deepglow::GlowPlan& plan) {
    wchar_t buf[600];
    std::swprintf(buf, 600,
                  L"種別=%ls 元画像=%ls 余白=%d → %dx%d | グロー: 作業空間=%dx%d 読み取り×%d 段数=%lu 開始段=%d | "
                  L"筋: 作業空間=%dx%d 読み取り×%d 段数=%lu | 半径=%.1f",
                  is_filter ? L"フィルタオブジェクト" : L"オブジェクト", desc_text(src).c_str(), plan.margin,
                  plan.canvas.width, plan.canvas.height, plan.main.warp.work.width, plan.main.warp.work.height,
                  plan.main.warp.taps, static_cast<unsigned long>(plan.main.weights.size()), plan.main.start_level,
                  plan.streak.warp.work.width, plan.streak.warp.work.height, plan.streak.warp.taps,
                  static_cast<unsigned long>(plan.streak.weights.size()), radius.value);
    std::wstring text = buf;
    auto& last = g_last_diag[video->object->effect_id];
    if (last == text) return;
    last = text;
    log_info(L"[DeepGlow2] %ls", text.c_str());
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

// 入力マスクの画像を本体の画像リソースに写し、置き方を決める。使えなければ null
ID3D11Texture2D* fetch_mask(FILTER_PROC_VIDEO* video, bool is_filter, deepglow::Size canvas, deepglow::MaskMap& map,
                            std::wstring& note) {
    if (!video->copy_image_resource || !video->get_image_resource_texture2d) return note = L"本体に画像リソースの機能が無い", nullptr;
    const int value = static_cast<int>(std::lround(mask_layer.value));
    // 相対は自分のオブジェクトのレイヤーから (本体の番号のまま足す)。番号は画面の表示 (1 から) を本体の番号 (0 から) に直す
    const int layer = mask_ref.value == 0 ? video->object->effect_layer + value : value - 1;
    if (layer < 0) return note = L"マスクのレイヤーが範囲外", nullptr;
    const wchar_t* name = L"resource:deepglow2_mask";
    const std::wstring src = L"layer:" + std::to_wstring(layer);
    if (!video->copy_image_resource(name, src.c_str())) return note = L"マスクのレイヤー " + std::to_wstring(layer) + L" に画像が無い", nullptr;
    ID3D11Texture2D* tex = video->get_image_resource_texture2d(name);
    if (!tex) return note = L"マスクの画像を取れない", nullptr;
    D3D11_TEXTURE2D_DESC md{};
    tex->GetDesc(&md);
    deepglow::MaskPlacement placement;
    if (mask_pos.value == 1) {
        // レイヤーの位置: マスクのオブジェクトと自分の位置・拡大率・回転の差 (フィルタオブジェクトは画面が基準)
        const OBJECT_HANDLE handle = video->get_image_object ? video->get_image_object(layer, 0.0) : nullptr;
        const deepglow::ObjectPose self = is_filter ? deepglow::ObjectPose{} : pose_of(video, nullptr);
        if (handle) placement = deepglow::relative_placement(self, pose_of(video, handle));
    }
    map = deepglow::make_mask_map(canvas, {static_cast<int>(md.Width), static_cast<int>(md.Height)}, placement);
    note = L"マスク=本体のレイヤー" + std::to_wstring(layer) + L" (" + std::to_wstring(md.Width) + L"x" +
           std::to_wstring(md.Height) + L") 自分=本体のレイヤー" + std::to_wstring(video->object->effect_layer);
    return tex;
}

// 本体の画像リソースに画像を写して返す (src = L"image:パス" / L"layer:番号")。使えなければ null と note
ID3D11Texture2D* fetch_resource(FILTER_PROC_VIDEO* video, const wchar_t* name, const std::wstring& src,
                                deepglow::Size& size, std::wstring& note) {
    if (!video->copy_image_resource || !video->get_image_resource_texture2d) return note = L"本体に画像リソースの機能が無い", nullptr;
    if (!video->copy_image_resource(name, src.c_str())) return note = src + L" を読めない", nullptr;
    ID3D11Texture2D* tex = video->get_image_resource_texture2d(name);
    if (!tex) return note = src + L" の画像を取れない", nullptr;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    size = {static_cast<int>(d.Width), static_cast<int>(d.Height)};
    return tex;
}

// 相対 / レイヤー番号 → 本体のレイヤー番号 (画面の表示 − 1。S4 の実機で確認済み)
int resolve_layer(FILTER_PROC_VIDEO* video, int ref_mode, double value) {
    const int v = static_cast<int>(std::lround(value));
    return ref_mode == 0 ? video->object->effect_layer + v : v - 1;
}

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    std::scoped_lock lock(g_mutex);
    const bool is_filter = video->object->is_filter_object();
    // S1 の実機確認で、フィルタオブジェクトでも object 画像 = 画面全体と確認済み
    ID3D11Texture2D* src = video->get_image_texture2d ? video->get_image_texture2d() : nullptr;
    if (!src) {
        log_error_once(L"get_image_texture2d() が null");
        return true;
    }
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    const deepglow::Size src_size{static_cast<int>(sd.Width), static_cast<int>(sd.Height)};

    deepglow::GlowSettings settings;
    settings.radius = radius.value;
    settings.falloff = falloff.value;
    settings.mode = glow_mode.value == 1 ? deepglow::GlowMode::Gaussian : deepglow::GlowMode::Exponential;
    settings.aspect = aspect.value;
    settings.angle_deg = angle.value;
    settings.quality = static_cast<deepglow::Quality>(std::clamp(blur_quality.value, 0, 2));
    settings.downsample = std::clamp(downsample.value, 0, 3);
    settings.expand = expand.value;
    settings.streak.enabled = streak_on.value;
    settings.streak.length = streak_length.value;
    settings.streak.thickness = streak_thickness.value;
    settings.streak.angle_deg = streak_angle.value;
    settings.rgb_radius = {radius_r.value, radius_g.value, radius_b.value};
    if (ca_mode.value == kCaRadius) settings.ca_radius = ca_strength.value / 100.0;
    const int tint = std::clamp(tint_mode.value, 0, 4);
    {
        const auto c = tint_color.value;
        settings.tint.color = deepglow::srgb8_to_linear(c.r, c.g, c.b);
        settings.tint.strength = tint_strength.value;
        if (tint == 1) settings.tint.mode = deepglow::TintMode::Multiply;
        if (tint == 4) {
            settings.tint.mode = deepglow::TintMode::Multicolor;
#ifdef DEEPGLOW_PROBE_COLORLIST
            const int num = std::clamp(tint_gradient.num, 0, 8);
            for (int i = 0; i < num; ++i) {
                const auto& v = tint_gradient.value[i];
                settings.tint.gradient.push_back(
                    {v.get_position() / 100.0, deepglow::srgb8_to_linear(v.color.r, v.color.g, v.color.b)});
            }
#else
            const auto add = [&](double pos, const FILTER_ITEM_COLOR& item) {
                const auto v = item.value;
                settings.tint.gradient.push_back({pos, deepglow::srgb8_to_linear(v.r, v.g, v.b)});
            };
            add(0.0, tint_inner);
            add(std::clamp(tint_middle_pos.value, 0.0, 1.0), tint_middle);
            add(1.0, tint_outer);
#endif
        }
    }
    const auto plan = deepglow::make_glow_plan(settings, src_size, !is_filter);
    if (diag_log.value) log_diag_if_changed(video, src, is_filter, plan);
    const bool glow_only = view.value == kGlowOnly;
    const bool view_input = view.value == kGlowInput;
    const float opacity = static_cast<float>(std::clamp(source_opacity.value / 100.0, 0.0, 1.0));
    // 光が無く、元画像もそのまま出すなら何もしない
    if (plan.main.empty() && plan.streak.empty() && view.value == kFinal && opacity >= 1.0f) return true;

    Pipeline& gpu = pipeline();
    GlowPassParams gp;
    gp.plan = plan;
    gp.threshold = static_cast<float>(threshold.value);
    gp.threshold_soft = static_cast<float>(threshold_soft.value);
    gp.streak_threshold = static_cast<float>(streak_threshold.value);
    gp.threshold_mode = std::clamp(threshold_mode.value, 0, 2);
    gp.saturation_bias = static_cast<float>(saturation_bias.value);
    gp.gamma_off = gamma.value == 1;
    if ((ca_mode.value == kCaShiftRadial || ca_mode.value == kCaShiftParallel) && ca_shift.value > 0.0) {
        gp.ca.enabled = true;
        gp.ca.parallel = ca_mode.value == kCaShiftParallel;
        if (gp.ca.parallel) {
            const double th = ca_angle.value * 3.14159265358979323846 / 180.0;
            gp.ca.dx = static_cast<float>(ca_shift.value * std::cos(th));
            gp.ca.dy = static_cast<float>(ca_shift.value * std::sin(th));
        } else {
            // 放射状: 元画像の角 (中心から対角線の半分) で「色収差のずれ」px ずれる
            const double half_diag = 0.5 * std::hypot(static_cast<double>(src_size.width), static_cast<double>(src_size.height));
            gp.ca.radial = static_cast<float>(ca_shift.value / std::max(half_diag, 1.0));
        }
    }
    // 画像ベースグロー
    if (ibg_source.value != 0) {
        std::wstring note;
        deepglow::Size isz;
        ID3D11Texture2D* tex = nullptr;
        int layer = -1;
        if (ibg_source.value == 1) {
            const std::wstring path = ibg_file.value ? ibg_file.value : L"";
            if (!path.empty()) tex = fetch_resource(video, L"resource:deepglow2_ibg", L"image:" + path, isz, note);
        } else {
            layer = resolve_layer(video, ibg_ref.value, ibg_layer.value);
            if (layer >= 0) tex = fetch_resource(video, L"resource:deepglow2_ibg", L"layer:" + std::to_wstring(layer), isz, note);
        }
        if (tex) {
            deepglow::MaskPlacement pl;
            if (ibg_pos.value == 2 && layer >= 0) {
                const OBJECT_HANDLE h = video->get_image_object ? video->get_image_object(layer, 0.0) : nullptr;
                const deepglow::ObjectPose self = is_filter ? deepglow::ObjectPose{} : pose_of(video, nullptr);
                if (h) pl = deepglow::relative_placement(self, pose_of(video, h));
            } else {
                pl = deepglow::fit_placement(plan.canvas, isz, ibg_pos.value == 1 ? deepglow::ImageFit::Cover : deepglow::ImageFit::Center,
                                             ibg_scale.value / 100.0);
            }
            gp.ibg = tex;
            gp.ibg_mode = std::clamp(ibg_mix.value, 1, 3);
            gp.ibg_map = deepglow::make_mask_map(plan.canvas, isz, pl);
        } else if (!note.empty()) {
            log_error_once(L"画像ベースグロー: " + note);
        }
    }
    std::wstring mask_note;
    if (mask_mode.value != 0) {
        gp.mask = fetch_mask(video, is_filter, plan.canvas, gp.mask_map, mask_note);
        gp.mask_luma = mask_mode.value == 2;
        gp.mask_invert = mask_invert.value;
        if (!gp.mask) log_error_once(L"入力マスク: " + mask_note);
        if (diag_log.value) {
            auto& last = g_last_diag[video->object->effect_id ^ 0x6d61736bLL];
            if (last != mask_note) {
                last = mask_note;
                log_info(L"[DeepGlow2] 入力マスク: %ls", mask_note.c_str());
            }
        }
    }
    gp.measure = measure_gpu.value;
    std::wstring error;
    if (!gpu.prepare(src, gp, error)) {
        log_error_once(error);
        return true;
    }
    ID3D11Texture2D* dst = src;
    if (plan.margin > 0) {
        video->set_image_data(nullptr, plan.canvas.width, plan.canvas.height);
        dst = video->get_image_texture2d();
    }
    CompositeParams cp;
    cp.gain = static_cast<float>(std::exp2(exposure.value));
    cp.glow_only = glow_only;
    cp.view_input = view_input;
    cp.blend = std::clamp(blend_mode.value, 0, 2);
    cp.source_opacity = opacity;
    cp.unmult = unmult.value;
    cp.tonemap = std::clamp(tonemap.value, 0, 3);
    cp.dither = dither.value;
    // レンズダート
    if (dirt_mode.value == 1) {
        cp.dirt_mode = 1;
        cp.dirt_seed = static_cast<float>(dirt_seed.value);
        // いちばん大きい粒の間隔: キャンバスの短い辺の 1/4 × 拡大率
        cp.dirt_size = static_cast<float>(std::min(plan.canvas.width, plan.canvas.height) * 0.25 * dirt_scale.value / 100.0);
    } else if (dirt_mode.value == 2) {
        const std::wstring path = dirt_file.value ? dirt_file.value : L"";
        std::wstring note;
        deepglow::Size dsz;
        ID3D11Texture2D* tex = path.empty() ? nullptr : fetch_resource(video, L"resource:deepglow2_dirt", L"image:" + path, dsz, note);
        if (tex) {
            cp.dirt_mode = 2;
            cp.dirt = tex;
            cp.dirt_map = deepglow::make_mask_map(
                plan.canvas, dsz, deepglow::fit_placement(plan.canvas, dsz, deepglow::ImageFit::Cover, dirt_scale.value / 100.0));
        } else if (!note.empty()) {
            log_error_once(L"レンズダート: " + note);
        }
    }
    cp.dirt_strength = static_cast<float>(dirt_strength.value);
    cp.blocky = plan.main.start_level > 0 && upscale.value == 1;
    cp.gamma_off = gp.gamma_off;
    if (tint == 2 || tint == 3) {
        // オーバーレイ・カラー化は合成のときに光全体へ
        cp.tint_mode = tint == 2 ? 1 : 2;
        cp.tint[0] = static_cast<float>(settings.tint.color.r);
        cp.tint[1] = static_cast<float>(settings.tint.color.g);
        cp.tint[2] = static_cast<float>(settings.tint.color.b);
        cp.tint[3] = static_cast<float>(std::clamp(tint_strength.value, 0.0, 1.0));
    }
    {
        // 筋の色 (sRGB の色をリニアに) × 強さ × 露出
        const auto c = streak_color.value;
        const double k = std::exp2(streak_strength.value + exposure.value);
        const unsigned char rgb[3] = {c.r, c.g, c.b};
        for (int i = 0; i < 3; ++i) {
            const double v = rgb[i] / 255.0;
            const double lin = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
            cp.streak_color[i] = static_cast<float>(lin * k);
        }
    }
    if (!gpu.present(dst, cp, error)) {
        log_error_once(error);
        return true;
    }
    std::wstring timing;
    if (measure_gpu.value && gpu.timer().report(60, timing)) {
        log_info(L"[DeepGlow2] GPU時間 %ls | %dx%d 段数=%lu 状態退避=%ls 作業用テクスチャ=%lu 枚 %.1f MB", timing.c_str(),
                 plan.canvas.width, plan.canvas.height, static_cast<unsigned long>(plan.main.weights.size()),
                 gpu.guard_mode() == GuardMode::Swap ? L"Swap" : L"Manual",
                 static_cast<unsigned long>(gpu.pool().count()),
                 static_cast<double>(gpu.pool().bytes()) / (1024.0 * 1024.0));
    }
    return true;
}

}  // namespace

//---------------------------------------------------------------------
//  公開関数
//---------------------------------------------------------------------
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { set_logger(logger); }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    log_info(L"[DeepGlow2] version 0.6.0 (S7) を読み込みました (本体 version=%lu)", static_cast<unsigned long>(version));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
    std::scoped_lock lock(g_mutex);
    pipeline().release();
}

EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
