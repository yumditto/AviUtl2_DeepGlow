#pragma once
// 本体の D3D11 デバイスを借りて、グローのコンピュートシェーダのパスを順に実行する部分。
//
// 1 フレームの流れ (本体の set_image_data をはさむので 2 回に分ける):
//   prepare(src) : 本体の画像を読み、base (元画像の写し) と光の層 (グロー・筋・光条・光芒) を作る。
//                  set_image_data で本体の画像が作り直される前に呼ぶ
//   present(dst) : base + 光を書き込み先 (広げた後の本体の画像、またはフレームバッファ) に書く
// どちらも本体の状態を StateGuard で退避・復元する。作業用テクスチャは TexturePool で使い回す
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "d3d_common.hpp"
#include "deepglow/color_space.hpp"
#include "deepglow/effects.hpp"
#include "deepglow/glow_plan.hpp"
#include "deepglow/mask.hpp"
#include "gpu_timer.hpp"
#include "state_guard.hpp"
#include "texture_pool.hpp"

namespace deepglow::win {

// 色収差 (ずらし): 光の段の R と B を読む位置をずらす (元画像はずらさない)。
// ずれ幅は段の位置 (芯 0 → 外側 1) を掛ける → 芯はずれず、外へ広がる光のフチだけが虹色に分かれる
struct ChromaticShift {
    bool enabled = false;
    bool parallel = false;   // true = 平行 (dx, dy だけずらす)、false = 放射状 (中心からの距離 × radial)
    float radial = 0.0f;     // 放射状: 中心から 1px 離れるごとのずれ (px)
    float dx = 0.0f, dy = 0.0f;
};

// 瞬き (S11): 強さ 0〜1 と速さ (回/秒)。細かさ・シード・時刻は共通 (TwinkleCommon)
struct Twinkle {
    float strength = 0.0f;
    float speed = 3.0f;
};
struct TwinkleCommon {
    float cell = 64.0f;  // px
    float seed = 0.0f;
    float time = 0.0f;   // 秒
    float shift_x = 0.0f, shift_y = 0.0f;  // 模様の位置を決めるときにキャンバスの px へ足すずれ (1.8.2)
};

// 位置マスク (S10): シェーダに渡す形。on_source = 光の元に掛ける (無ければ出た光)
struct GpuPositionMask {
    int shape = 0;
    bool invert = false;
    bool on_source = false;
    float a[4] = {0, 0, 1, 0};  // (中心 x, y [キャンバスの px], cos, sin)
    float b[4] = {200, 200, 100, 1};  // (幅/2, 高さ/2, ぼかし, 強さ)
};

struct GlowPassParams {
    GlowPlan plan;                // core の make_glow_plan の結果 (余白・作業空間・段・重み・品質)
    ColorSpace cs;                // 色空間 (S11)
    float threshold = 0.0f;       // しきい値 (入力の値の色。出現を反映したもの)
    float threshold_soft = 0.0f;  // しきい値の幅 (0〜1)
    int threshold_mode = 0;       // しきい値の種類: 0 = 最大成分, 1 = 輝度, 2 = RGB ごと
    float saturation_bias = 0.0f; // 彩度の偏り (-1〜1)
    ID3D11Texture2D* mask = nullptr;  // 入力マスク (本体の画像リソース。null なら無し)
    MaskMap mask_map;             // マスクの置き方
    bool mask_luma = false;       // マスクは輝度 (false ならアルファ)
    bool mask_invert = false;
    ChromaticShift ca;            // 色収差 (ずらし)。色収差 (半径) は計画の段の重みに入っている
    // 画像ベースグロー (S7): 光の元を別の画像にする。0 = なし, 1 = 置き換え, 2 = 乗算, 3 = 加算
    int ibg_mode = 0;
    ID3D11Texture2D* ibg = nullptr;  // 本体の画像リソース (画像ファイル / 別のレイヤー)
    MaskMap ibg_map;              // 置き方
    // 輪郭 (S13): 光の元 = このオブジェクトの輪郭。混ぜ方は ibg_mode (1〜3) を使う
    bool edge = false;
    float edge_width = 3.0f;
    int edge_pos = 1;             // 0 = 内側, 1 = 中央, 2 = 外側
    // 筋・光条だけの追加のしきい値 (計算のリニア。0 なら無し) と瞬き
    float streak_threshold = 0.0f;
    float rays_threshold = 0.0f;
    Twinkle streak_twinkle, rays_twinkle;
    TwinkleCommon twinkle;
    // 光芒 (S13)
    bool shine = false;
    float shine_cx = 0.0f, shine_cy = 0.0f;  // 中心 (キャンバスの px)
    float shine_threshold = 0.0f;            // 計算のリニア
    std::array<ShinePass, kShinePasses> shine_passes{};
    int shine_div = 2;            // キャンバスの 1/2 (品質「低」は 1/4) で計算する
    GpuPositionMask pmask;        // 位置マスク (on_source のときだけここで使う)
    // 画像の形の絞り (1.8.0)。plan.iris.image のとき使う。id が同じなら中身も同じ (GPU へ送り直さない)
    const IrisShape* iris_shape = nullptr;
    std::uint64_t iris_shape_id = 0;
    bool wide = false;            // 広い光も作るか (レンズダートを使うとき。1.8.2)
    bool measure = false;         // GPU 時間を測るか
    std::uint64_t owner = 0;      // 作業用テクスチャの持ち主 (deepglow::pool_owner_key。S17)
};

struct CompositeParams {
    float gain = 1.0f;       // 光の強さ (露出・出現・ちらつき)
    bool glow_only = false;  // グローのみ
    bool blocky = false;     // ダウンサンプリングした光を補間なしで拡大する
    float streak_color[3] = {0, 0, 0};  // 筋の色 (計算のリニア) × 強さ
    float rays_color[3] = {0, 0, 0};    // 光条の色 (計算のリニア) × 強さ (S10)
    int tint_mode = 0;       // 0 = なし, 1 = オーバーレイ, 2 = カラー化, 3 = ソフトライト (乗算・マルチカラーは段の重みに入っている)
    float tint[4] = {1, 1, 1, 0};  // 色 (計算のリニア) と強さ
    // 出力 (S6)
    int blend = 0;                 // 合成モード: 0 = 加算, 1 = スクリーン, 2 = 比較(明)
    bool view_input = false;       // 表示 = グローの入力 (しきい値・マスクをかけた光の元)
    float source_opacity = 1.0f;   // 元画像の不透明度 (0〜1)
    bool unmult = true;            // アンマルチ (光の明るさから不透明度を作る)
    int tonemap = 0;               // 0 = なし, 1〜8 = glow.hlsl の tonemap の種類
    float tonemap_strength = 1.0f; // 0〜1 (1.9.0)
    // 確認用の表示 (1.9.0): 0 = なし, 4 = レンズダートの画像, 5 = レンズダートの範囲, 6 = レンズダートの光だけ (glow_only と一緒に使う)
    int show = 0;
    bool dither = true;            // 光で増えた所に ±1/255 のディザ
    int range = 0;                 // 光の出る範囲 (S10): 0 = 両方, 1 = 外側だけ, 2 = 内側だけ
    bool flicker_source = false;   // 元画像もちらつかせる (S10)
    float source_flicker = 1.0f;
    GpuPositionMask pmask;         // 位置マスク (on_source でないときだけここで使う)
    // レンズダート (S7): 0 = なし, 1 = 自動生成, 2 = 画像 (画像ファイル・別のレイヤー)
    int dirt_mode = 0;
    ID3D11Texture2D* dirt = nullptr;  // 画像 (本体の画像リソース)
    MaskMap dirt_map;
    float dirt_strength = 1.0f;
    float dirt_seed = 0.0f;
    float dirt_size = 200.0f;      // 自動生成のいちばん大きい粒の間隔 (px)
    Twinkle dirt_twinkle;          // (S11)
    // 1.9.0: 光の色に染める (1 = 光の色ごと, 0 = 光の明るさだけ)、範囲 (汚れに掛ける光) の露出の倍率とガンマ、端を繰り返す
    float dirt_inherit = 1.0f;
    float dirt_range_gain = 1.0f;
    float dirt_range_gamma = 1.0f;
    bool dirt_repeat = false;
    // 光芒 (S13)
    float shine_color[3] = {0, 0, 0};  // 計算のリニア × 強さ
    float shine_mura = 0.0f;       // 0〜1
    float shine_mura_count = 120.0f;
    float shine_mura_time = 0.0f;  // 時刻 × 速さ
    float shine_seed = 0.0f;
};

class Pipeline {
public:
    bool prepare(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error);
    // 成功しても error に文が入ることがある (レンズダートの画像を読めず、ダートなしで描いたとき)
    bool present(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error);

    GuardMode guard_mode() const { return guard_mode_; }
    GpuTimer& timer() { return timer_; }
    const TexturePool& pool() const { return pool_; }
    // 最後の prepare で、絞りを細かい段で計算した計画 (1.10.0。診断用)
    const IrisFine& fine() const { return fine_; }

    // 診断: 本体の画像の 1 画素を CPU に読む (R16G16B16A16_FLOAT のときだけ。GPU を待つので診断のときだけ使う)
    bool read_pixel(ID3D11Texture2D* src, int x, int y, float rgba[4], std::wstring& error);

    // 絞りの形 (1.8.0): 本体の画像を CPU に読む。use(幅, 高さ, 行を rgba で読む関数) を 1 回呼ぶ。
    // GPU を待つので、画像が変わったときだけ使う
    using RowReader = std::function<void(int y, float* rgba)>;
    bool read_image(ID3D11Texture2D* src, const std::function<void(int, int, const RowReader&)>& use, std::wstring& error);
    // 別のレイヤーの形 (1.9.0): 画像の範囲 area を GPU で f × f 画素ずつ平均して (core の iris_mask の読み方)、CPU に読む。
    // half = 半精度の RGBA を size の大きさで詰めたもの (0〜1)。GPU を待つ。prepare の前に使う
    bool read_cells(ID3D11Texture2D* src, const PixelRect& area, int f, Size size, std::vector<std::uint16_t>& half, std::wstring& error);
    // 表示「絞りの形」(1.9.0): 絞りの形だけを、黒の上に白で dst に描く。prepare は要らない
    bool draw_iris_form(ID3D11Texture2D* dst, const IrisPlan& form, const IrisShape* shape, std::uint64_t shape_id, const ColorSpace& cs,
                        std::wstring& error);

    // 持っている D3D のオブジェクトをすべて手放す (プラグインの終了時)
    void release() { *this = Pipeline{}; }
    // 処理が途中で失敗したとき: 作りかけのものと作業用テクスチャを手放す (次のフレームは初めから。1.8.2)
    void abandon();

    // 処理は続けられたが、ログに残したいこと (絞りのシェーダを作れず指数で代わりに描いた、など。1.5.0)
    const std::wstring& notice() const { return notice_; }

private:
    bool ensure_device(ID3D11Device* device, std::wstring& error);
    bool prepare_layers(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error);
    bool composite(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error);
    struct Pass;
    struct LayerRun;
    void dispatch(ID3D11DeviceContext* ctx, const Pass& pass);
    // 光の層 1 つを作る (キャンバスの段 0 → 作業空間 → 縮小 → 足し上げ)。戻り値はその層の光 (top 段)
    PoolTexture* run_layer(ID3D11DeviceContext* ctx, const GlowLayer& layer, const LayerRun& run, std::wstring& error);
    // 絞り (1.5.0): 段 j の画像 src を絞りの形の光と FFT でたたみ込む (iris.hlsl)。戻り値は段 j の大きさの光。
    // wide_out があれば、段 wide_at 以上の光の割合を掛けた「広い光」も作る
    bool ensure_iris(std::wstring& error);
    // rect = 段 j で光の元が 0 でないかもしれない範囲 (S16。外は読まない)
    // 画像の形 (1.8.0): 核のシェーダと、形の表 (GPU の画像) を用意する。使えなければ false
    bool ensure_iris_shape(ID3D11DeviceContext* ctx, const IrisShape* shape, std::uint64_t id, std::wstring& error);
    PoolTexture* run_iris(ID3D11DeviceContext* ctx, const GlowLayer& layer, const IrisPlan& ip, PoolTexture* src,
                          const PixelRect& rect, const LayerRun& run, PoolTexture** wide_out, int wide_at, std::wstring& error);
    // 絞りを細かい段で計算する (1.10.0): 段の画像 src を、計画 f の大きさの FFT でたたみ込む。戻り値は光の届く範囲 (f.out) の大きさの光
    bool ensure_fine(bool image, std::wstring& error);
    PoolTexture* run_fine(ID3D11DeviceContext* ctx, const IrisFine& f, PoolTexture* src, std::wstring& error);
    // その光 shaped に内側の段の光 inner (無ければ null) を足して、段の大きさにする。色収差 (ずらし) もここでかける。
    // wide_out があれば広い光も作る (part = 段 wide_at から外のぼかし。無ければ null)
    PoolTexture* merge_fine(ID3D11DeviceContext* ctx, const GlowLayer& layer, const IrisFine& f, PoolTexture* shaped, PoolTexture* inner,
                            PoolTexture* part, const LayerRun& run, PoolTexture** wide_out, int wide_at, std::wstring& error);
    bool make_srv(ID3D11Texture2D* tex, ComPtr<ID3D11ShaderResourceView>& srv, const wchar_t* what, std::wstring& error);
    // 書き込み先 (大きさは canvas のはず) の UAV
    bool make_dst_uav(ID3D11Texture2D* dst, Size canvas, ComPtr<ID3D11UnorderedAccessView>& uav, std::wstring& error);

    ComPtr<ID3D11Device> device_;
    bool ready_ = false;          // device_ で使うものが全部そろった
    std::wstring device_error_;   // そろえられなかった理由 (同じデバイスでは作り直さない。シェーダの作り直しは重い。1.8.2)
    ComPtr<ID3DDeviceContextState> own_state_;
    ComPtr<ID3D11ComputeShader> cs_prefilter_, cs_down_, cs_warp_, cs_upcombine_, cs_shine_, cs_composite_;
    ComPtr<ID3D11Buffer> cb_;
    // 絞り (1.5.0)。使うときに初めて作る (作れなければ指数で描き、notice_ に残す)
    ComPtr<ID3D11ComputeShader> cs_iris_kernel_, cs_iris_source_, cs_iris_cols_, cs_iris_multiply_, cs_iris_output_,
        cs_iris_shift_;
    ComPtr<ID3D11Buffer> cb_iris_;
    bool iris_failed_ = false;
    // 画像の形 (1.8.0)
    ComPtr<ID3D11ComputeShader> cs_iris_kernel_image_;
    bool iris_image_failed_ = false;
    // 細かい段での計算 (1.10.0)。使うときに初めて作る
    ComPtr<ID3D11ComputeShader> cs_fine_fft_, cs_fine_multiply_, cs_fine_merge_, cs_fine_kernel_, cs_fine_kernel_image_;
    std::wstring fine_error_;             // 作れなかった理由 (同じデバイスでは作り直さない)
    double fine_limit_ = kFineMaxArea;    // FFT の画素数の上限。GPU のメモリが足りなければ下げる
    // 別のレイヤーの形と、表示「絞りの形」(1.9.0)
    ComPtr<ID3D11ComputeShader> cs_iris_reduce_, cs_iris_view_;
    std::wstring iris_reduce_error_, iris_view_error_;  // 作れなかった理由 (同じデバイスでは作り直さない)
    ComPtr<ID3D11Texture2D> cells_staging_;             // read_cells 用
    struct ShapeTexture {
        std::uint64_t id = 0, used = 0;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
    };
    std::vector<ShapeTexture> shape_textures_;  // 最近使ったもの (最大 kShapeTextures)
    std::uint64_t shape_clock_ = 0;
    ID3D11ShaderResourceView* shape_srv_ = nullptr;  // この回に使うもの
    std::wstring notice_;
    ComPtr<ID3D11SamplerState> lin_border_, point_border_;
    ComPtr<ID3D11Texture2D> staging_;  // read_pixel 用 (1x1)
    TexturePool pool_;
    GpuTimer timer_;
    GuardMode guard_mode_ = GuardMode::Swap;

    // prepare で作ったもの (present まで有効)
    GlowPlan plan_;
    ColorSpace cs_;
    TwinkleCommon twinkle_;
    float shine_cx_ = 0.0f, shine_cy_ = 0.0f;
    PoolTexture* base_ = nullptr;    // 元画像の写し (入力の値の乗算済みα。大きさは元画像と同じ)
    PoolTexture* canvas0_ = nullptr; // キャンバスの段 0 (光の元。計算のリニア)
    PoolTexture* glow_ = nullptr;    // 丸いグロー (top 段。段 0 を合成で作るときは段 1 の足し上げ)
    int glow_level_ = 0;             // glow_ の段
    IrisFine fine_;                  // 絞りを細かい段で計算する計画 (1.10.0。使わなければ enabled = false)
    bool glow_canvas_ = false;       // glow_ と wide_ は作業空間ではなくキャンバスの上にある (1.10.0)
    std::array<float, 3> weight0_{}; // 段 0 を合成で作るときの重み
    PixelRect src_rect_;                  // S16: キャンバスの段 0 で光の元が 0 でないかもしれない範囲
    PixelRect fuse_act_;                  // S16: 合成で段 0 を作るときに、段 0 のぼかしを読む範囲
    PoolTexture* streak_ = nullptr;  // 筋
    PoolTexture* wide_ = nullptr;    // 広い光 (外側の段だけを足し上げたもの)。レンズダートで使う
    int wide_level_ = 0;
    std::vector<PoolTexture*> rays_; // 光条の線 (S10)
    PoolTexture* shine_ = nullptr;   // 光芒 (S13)
    ShineAxis shine_w_, shine_h_;    // 光芒の画像の横・縦の並び (1.8.2)
    bool prepared_ = false;
};

// プロセスで 1 つ (呼び出し側で排他すること)
Pipeline& pipeline();

}  // namespace deepglow::win
