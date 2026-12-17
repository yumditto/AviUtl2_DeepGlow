#pragma once
// 本体の D3D11 デバイスを借りて、グローのコンピュートシェーダのパスを順に実行する部分。
//
// 1 フレームの流れ (本体の set_image_data をはさむので 2 回に分ける):
//   prepare(src) : 本体の画像を読み、base (余白付きの元画像) とグロー (ピラミッドを足し上げたもの) を作る。
//                  set_image_data で本体の画像が作り直される前に呼ぶ
//   present(dst) : base + グローを書き込み先 (広げた後の本体の画像、またはフレームバッファ) に書く
// どちらも本体の状態を StateGuard で退避・復元する。作業用テクスチャは TexturePool で使い回す
#include <string>
#include <vector>

#include "d3d_common.hpp"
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

struct GlowPassParams {
    GlowPlan plan;                // core の make_glow_plan の結果 (余白・作業空間・段・重み・品質)
    float threshold = 0.0f;       // しきい値 (sRGB の色の最大成分)
    float threshold_soft = 0.0f;  // しきい値の幅 (0〜1)
    float streak_threshold = 0.0f;  // 筋だけの追加のしきい値 (sRGB の明るさ。0 なら無し)
    int threshold_mode = 0;       // しきい値の種類: 0 = 最大成分, 1 = 輝度, 2 = RGB ごと
    float saturation_bias = 0.0f; // 彩度の偏り (-1〜1)
    bool gamma_off = false;       // ガンマ補正オフ (sRGB の値のまま計算)
    ID3D11Texture2D* mask = nullptr;  // 入力マスク (本体の画像リソース。null なら無し)
    MaskMap mask_map;             // マスクの置き方
    bool mask_luma = false;       // マスクは輝度 (false ならアルファ)
    bool mask_invert = false;
    ChromaticShift ca;            // 色収差 (ずらし)。色収差 (半径) は計画の段の重みに入っている
    // 画像ベースグロー (S7): 光の元を別の画像にする。0 = なし, 1 = 置き換え, 2 = 乗算, 3 = 加算
    int ibg_mode = 0;
    ID3D11Texture2D* ibg = nullptr;  // 本体の画像リソース (画像ファイル / 別のレイヤー)
    MaskMap ibg_map;              // 置き方
    bool measure = false;         // GPU 時間を測るか
};

struct CompositeParams {
    float gain = 1.0f;       // 光の強さ (露出)
    bool glow_only = false;  // グローのみ
    bool blocky = false;     // ダウンサンプリングした光を補間なしで拡大する
    float streak_color[3] = {0, 0, 0};  // 筋の色 (リニア) × 強さ
    bool gamma_off = false;  // ガンマ補正オフ (prepare と同じにすること)
    int tint_mode = 0;       // 0 = なし, 1 = オーバーレイ, 2 = カラー化 (乗算・マルチカラーは段の重みに入っている)
    float tint[4] = {1, 1, 1, 0};  // 色 (リニア) と強さ
    // 出力 (S6)
    int blend = 0;                 // 合成モード: 0 = 加算, 1 = スクリーン, 2 = 比較(明)
    bool view_input = false;       // 表示 = グローの入力 (しきい値・マスクをかけた光の元)
    float source_opacity = 1.0f;   // 元画像の不透明度 (0〜1)
    bool unmult = true;            // アンマルチ (光の明るさから不透明度を作る)
    int tonemap = 0;               // 0 = なし, 1 = ソフト, 2 = フィルミック, 3 = シネマ
    bool dither = true;            // 光で増えた所に ±1/255 のディザ
    // レンズダート (S7): 0 = なし, 1 = 自動生成, 2 = 画像
    int dirt_mode = 0;
    ID3D11Texture2D* dirt = nullptr;  // 画像 (本体の画像リソース)
    MaskMap dirt_map;
    float dirt_strength = 1.0f;
    float dirt_seed = 0.0f;
    float dirt_size = 200.0f;      // 自動生成のいちばん大きい粒の間隔 (px)
};

class Pipeline {
public:
    bool prepare(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error);
    bool present(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error);

    GuardMode guard_mode() const { return guard_mode_; }
    GpuTimer& timer() { return timer_; }
    const TexturePool& pool() const { return pool_; }

    // 診断: 本体の画像の 1 画素を CPU に読む (R16G16B16A16_FLOAT のときだけ。GPU を待つので診断のときだけ使う)
    bool read_pixel(ID3D11Texture2D* src, int x, int y, float rgba[4], std::wstring& error);

    // 持っている D3D のオブジェクトをすべて手放す (プラグインの終了時)
    void release() { *this = Pipeline{}; }

private:
    bool ensure_device(ID3D11Device* device, std::wstring& error);
    struct Pass;
    void dispatch(ID3D11DeviceContext* ctx, const Pass& pass);
    // 光の層 1 つを作る (キャンバスの段 0 → 作業空間 → 縮小 → ぼかし → 足し上げ)。戻り値はその層のグロー
    PoolTexture* run_layer(ID3D11DeviceContext* ctx, const GlowLayer& layer, PoolTexture* canvas0, Size canvas,
                           const QualityParams& q, float extra_threshold, float threshold_soft, bool gamma_off,
                           const ChromaticShift& ca, PoolTexture** wide, std::wstring& error);
    bool make_srv(ID3D11Texture2D* tex, ComPtr<ID3D11ShaderResourceView>& srv, const wchar_t* what, std::wstring& error);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3DDeviceContextState> own_state_;
    ComPtr<ID3D11ComputeShader> cs_prefilter_, cs_down_, cs_warp_, cs_blur_, cs_upcombine_, cs_composite_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11SamplerState> lin_border_, point_border_;
    ComPtr<ID3D11Texture2D> staging_;  // read_pixel 用 (1x1)
    TexturePool pool_;
    GpuTimer timer_;
    GuardMode guard_mode_ = GuardMode::Swap;

    // prepare で作ったもの (present まで有効)
    PoolTexture* base_ = nullptr;  // 余白付きの元画像 (sRGB の乗算済みα)
    PoolTexture* glow_ = nullptr;    // 丸いグロー (リニア、作業空間の start_level の段)
    PoolTexture* streak_ = nullptr;  // 筋 (リニア)
    PoolTexture* input_ = nullptr;   // グローの入力 (キャンバスの段 0、リニア)。表示 = グローの入力で使う
    PoolTexture* wide_ = nullptr;    // 広い光 (外側の段だけを足し上げたもの)。レンズダートで使う
    Warp warp_, streak_warp_;        // 合成で読むときの変換
    bool prepared_ = false;
};

// プロセスで 1 つ (呼び出し側で排他すること)
Pipeline& pipeline();

}  // namespace deepglow::win
