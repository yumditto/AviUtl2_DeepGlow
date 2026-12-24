#include "pipeline.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "deepglow/half.hpp"
#include "deepglow/plan.hpp"
#include "deepglow_shaders.hpp"

namespace deepglow::win {
namespace {

constexpr int kGroup = 8;                // シェーダの numthreads(8, 8, 1)
constexpr std::uint64_t kTrimAge = 300;  // これだけのフレーム使われない作業用テクスチャは手放す
constexpr int kSrvCount = 14;            // t0〜t13
constexpr std::size_t kShapeTextures = 8;  // GPU に置いておく画像の形の数 (1.8.0)

// glow.hlsl の cbuffer GlowParams と同じ並び (16 バイト境界)
struct GlowConstants {
    int src_size[2];
    int dst_size[2];
    int offset[2];
    int flags;
    int taps;
    float p0[4];
    float p1[4];
    float l0_m[4], l0_c[4], l0_s[4];  // 光の層 0 (丸いグロー / cs_warp の対象)
    float l1_m[4], l1_c[4], l1_s[4];  // 光の層 1 (筋)
    float streak_color[4];
    float tint[4];
    float dirt_m[4], dirt_c[4], dirt_s[4], dirt_p[4];  // レンズダート
    float rays_color[4];                               // S10
    float pmask_a[4], pmask_b[4];
    float cs_p[4];                                     // S11
    float cs_to[3][4];
    float cs_from[3][4];
    float luma_in[4], luma_w[4];
    float tw_a[4], tw_b[4];
    float bk0[4], bk1[4];
    float tex_sz[4];
    float ray_m[6][4], ray_c[6][4], ray_s[6][4];
    float shine_a[4], shine_b[4], shine_c[4], shine_d[4], shine_color[4];  // S13
    float edge_p[4];
    float fuse_a[4], fuse_b[4], fuse_w[4];             // S14
    float act[4] = {-1e30f, -1e30f, 1e30f, 1e30f};     // S16: 光の元が 0 でないかもしれない範囲 (既定は全体)
    float wr[4] = {-1e30f, -1e30f, 1e30f, 1e30f};      // S16: 前処理が書く範囲 (外は誰も読まない。既定は全体)
    float out_p[4];                                    // 1.9.0: トーンマッピング・確認用の表示
    float dirt_q[4];                                   // 1.9.0: レンズダートの範囲と繰り返し
};
static_assert(sizeof(GlowConstants) == 1024);
static_assert(offsetof(GlowConstants, rays_color) == 256);
static_assert(offsetof(GlowConstants, cs_p) == 304);
static_assert(offsetof(GlowConstants, ray_m) == 528);
static_assert(offsetof(GlowConstants, shine_a) == 816);
static_assert(offsetof(GlowConstants, fuse_a) == 912);
static_assert(offsetof(GlowConstants, out_p) == 992);

// iris.hlsl の cbuffer IrisParams と同じ並び (1.5.0)
struct IrisConstants {
    int fft[4];
    int area[4];
    int flags[4];
    int rect[4];
    float shape[4];
    float phase[4];
    float energy[4];
    float wide[4];
    float ca[4];
    float edge[4];  // 1.5.1 輪郭のくっきり (x = 1 で使う)、y = 数を決めて重ねる形の数 (1.10.0)
    float band_a[kIrisMaxBands][4];
    float band_b[kIrisMaxBands][4];
    float band_d[kIrisMaxBands][4];
    float band_f[kIrisMaxBands][4];  // 1.5.1
    float step_a[kIrisMaxSteps][4];  // 1.10.0 重なりの数
    float step_f[kIrisMaxSteps][4];
    int line_in[4];  // 1.10.0 細かい段での計算
    int line_out[4];
    float fine[4];
    float map[4];
    float mid[4];
    float uv1[4];
    float uv2[4];
};
static_assert(sizeof(IrisConstants) == 2320);
static_assert(offsetof(IrisConstants, band_a) == 160);
static_assert(offsetof(IrisConstants, band_f) == 928);
static_assert(offsetof(IrisConstants, step_a) == 1184);
static_assert(offsetof(IrisConstants, line_in) == 2208);
constexpr DXGI_FORMAT kFftFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;  // FFT の途中 (複素数 2 つ)

// iris.hlsl のシェーダを 1 つ動かす (t2 = 形の表は呼び出し側で付け外しする)
void run_iris_shader(ID3D11DeviceContext* ctx, ID3D11Buffer* cb, ID3D11SamplerState* smp, ID3D11ComputeShader* cs, const IrisConstants& c,
                     ID3D11ShaderResourceView* t0, ID3D11ShaderResourceView* t1, ID3D11UnorderedAccessView* u0,
                     ID3D11UnorderedAccessView* u1, int gx, int gy) {
    ctx->UpdateSubresource(cb, 0, nullptr, &c, 0, 0);
    ctx->CSSetShader(cs, nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ctx->CSSetSamplers(0, 1, &smp);
    ID3D11ShaderResourceView* srv[2] = {t0, t1};
    ID3D11UnorderedAccessView* uav[2] = {u0, u1};
    ctx->CSSetShaderResources(0, 2, srv);
    ctx->CSSetUnorderedAccessViews(0, 2, uav, nullptr);
    ctx->Dispatch(static_cast<UINT>(gx), static_cast<UINT>(gy), 1);
    ID3D11ShaderResourceView* no_srv[2] = {};
    ID3D11UnorderedAccessView* no_uav[2] = {};
    ctx->CSSetShaderResources(0, 2, no_srv);
    ctx->CSSetUnorderedAccessViews(0, 2, no_uav, nullptr);
}

// 絞りの形 (多角形の物差し・画像の向きと大きさ) を定数に入れる
void set_iris_form(IrisConstants& c, const IrisPlan& ip) {
    c.shape[0] = ip.sector;
    c.shape[1] = ip.apothem;
    c.shape[2] = ip.shape_scale;
    c.shape[3] = ip.roundness;
    c.phase[0] = ip.phase;
}

// 光 (帯・数を決めて重ねる形・光の量) を定数に入れる
void set_iris_light(IrisConstants& c, const IrisPlan& ip) {
    const int nb = std::min(static_cast<int>(ip.bands.size()), kIrisMaxBands), ns = std::min(static_cast<int>(ip.steps.size()), kIrisMaxSteps);
    c.area[3] = nb;
    if (ip.edge > 0.0f) c.edge[0] = 1.0f;  // 輪郭のくっきり (1.5.1)
    c.edge[1] = static_cast<float>(ns);
    for (int k = 0; k < 3; ++k) {
        c.energy[k] = ip.energy[static_cast<size_t>(k)];
        for (int b = 0; b < nb; ++b) {
            const IrisBand& band = ip.bands[static_cast<size_t>(b)];
            c.band_a[b][0] = band.rho0;
            c.band_b[b][k] = band.inv_rho1_sq[k];
            c.band_d[b][k] = band.density[k];
            c.band_f[b][k] = band.flat[k];
        }
        for (int i = 0; i < ns; ++i) {
            c.step_a[i][k] = ip.steps[static_cast<size_t>(i)].inv_rho_sq[k];
            c.step_f[i][k] = ip.steps[static_cast<size_t>(i)].value[k];
        }
    }
}

bool compile_cs(ID3D11Device* device, const char* src, const char* file, const char* entry, ComPtr<ID3D11ComputeShader>& out,
                std::wstring& error) {
    ComPtr<ID3DBlob> blob, errors;
    const HRESULT hr = D3DCompile(src, std::strlen(src), file, nullptr, nullptr, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                  0, &blob, &errors);
    if (FAILED(hr)) {
        std::wstring msg = hr_text(L"D3DCompile", hr);
        msg += L" (";
        for (const char* p = entry; *p; ++p) msg += static_cast<wchar_t>(*p);
        msg += L")";
        if (errors) {
            const char* text = static_cast<const char*>(errors->GetBufferPointer());
            msg += L" ";
            for (SIZE_T i = 0; i < errors->GetBufferSize() && text[i] && msg.size() < 900; ++i)
                msg += static_cast<wchar_t>(static_cast<unsigned char>(text[i]));
        }
        error = msg;
        return false;
    }
    const HRESULT hc = device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &out);
    if (FAILED(hc)) return error = hr_text(L"CreateComputeShader", hc), false;
    return true;
}

bool compile_cs(ID3D11Device* device, const char* entry, ComPtr<ID3D11ComputeShader>& out, std::wstring& error) {
    return compile_cs(device, shaders::k_glow, "glow.hlsl", entry, out, error);
}

void set_size(int out[2], int w, int h) {
    out[0] = w;
    out[1] = h;
}

void set_size(int out[2], const PoolTexture* t) { set_size(out, t->width, t->height); }

void set4(float out[4], const float in[4]) { std::copy(in, in + 4, out); }

// S16: 光の元が 0 でないかもしれない範囲をシェーダの act に
void set_act(float out[4], const PixelRect& r) {
    out[0] = static_cast<float>(r.x0);
    out[1] = static_cast<float>(r.y0);
    out[2] = static_cast<float>(r.x1);
    out[3] = static_cast<float>(r.y1);
}

// 層の変換を定数に入れる。m は cs_warp なら B、合成なら A。sz は cs_warp の (1/作業空間, 1/キャンバス)
void set_layer(float m[4], float c[4], float sz[4], const Warp& w, const float mat[4], Size canvas) {
    set4(m, mat);
    c[0] = static_cast<float>(canvas.width) * 0.5f;
    c[1] = static_cast<float>(canvas.height) * 0.5f;
    c[2] = w.origin[0];
    c[3] = w.origin[1];
    sz[0] = 1.0f / static_cast<float>(std::max(w.work.width, 1));  // 層が無いとき (大きさ 0) も割らない
    sz[1] = 1.0f / static_cast<float>(std::max(w.work.height, 1));
    sz[2] = 1.0f / static_cast<float>(std::max(canvas.width, 1));
    sz[3] = 1.0f / static_cast<float>(std::max(canvas.height, 1));
}

// 合成で層を読む変換: A、中心、段の uv = 段 0 の px × s.xy + s.zw
void set_read(float m[4], float c[4], float s[4], const GlowLayer& layer, int level, Size canvas) {
    float unused[4];
    set_layer(m, c, unused, layer.warp, layer.warp.a, canvas);
    level_uv_map(layer.pyramid, level, s);
}

void set_color_space(GlowConstants& c, const ColorSpace& cs) {
    c.cs_p[0] = static_cast<float>(cs.transfer);
    c.cs_p[1] = static_cast<float>(cs.gamma);
    c.cs_p[2] = cs.matrix ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            c.cs_to[i][j] = static_cast<float>(cs.to[i][j]);
            c.cs_from[i][j] = static_cast<float>(cs.from[i][j]);
        }
        c.luma_in[i] = static_cast<float>(cs.luma_in[i]);
        c.luma_w[i] = static_cast<float>(cs.luma_w[i]);
    }
}

void set_twinkle(GlowConstants& c, const Twinkle& t, const TwinkleCommon& common) {
    c.tw_a[0] = std::clamp(t.strength, 0.0f, 1.0f);
    c.tw_a[1] = t.speed;
    c.tw_a[2] = std::max(common.cell, 1.0f);
    c.tw_a[3] = common.seed;
    c.tw_b[0] = common.time;
    c.tw_b[1] = common.shift_x;
    c.tw_b[2] = common.shift_y;
}

void set_pmask(GlowConstants& c, int& flags, const GpuPositionMask& m) {
    if (m.shape == 0) return;
    flags |= (std::clamp(m.shape, 0, 3) << 25) | (m.invert ? (1 << 27) : 0);
    set4(c.pmask_a, m.a);
    set4(c.pmask_b, m.b);
}

}  // namespace

struct Pipeline::Pass {
    ID3D11ComputeShader* cs = nullptr;
    ID3D11ShaderResourceView* srv[kSrvCount] = {};
    ID3D11UnorderedAccessView* uav[2] = {};
    GlowConstants c{};
    int width = 0, height = 0;  // 実行する大きさ (書く側)
};

// run_layer の設定
struct Pipeline::LayerRun {
    PoolTexture* canvas0 = nullptr;
    Size canvas;
    QualityParams q;
    BlurKernel kernel;
    ColorSpace cs;
    float extra_threshold = 0.0f;  // 計算のリニア (0 なら無し)
    float threshold_soft = 0.0f;
    const Twinkle* twinkle = nullptr;  // 瞬き (null なら無し)
    TwinkleCommon tw_common;
    ChromaticShift ca;
    int stop_level = 0;            // この段まで足し上げる (段 0 を合成で作るときは 1)
    bool level0_from_canvas = false;  // 変換なしならキャンバスの段 0 を段 0 にする (丸いグローだけのとき)
    PoolTexture** wide = nullptr;  // 広い光 (外側の段だけを足し上げた途中の結果)
    int* wide_level = nullptr;
    const IrisPlan* iris = nullptr;  // 絞り (1.5.0。丸いグローで使うとき)
    const IrisFine* fine = nullptr;  // 絞りを細かい段で計算する (1.10.0)。iris と一緒に渡す
    // S16: キャンバスの段 0 で光の元が 0 でないかもしれない範囲 (null なら分からない = 全体)
    const PixelRect* src_rect = nullptr;
};

Pipeline& pipeline() {
    static Pipeline instance;
    return instance;
}

bool Pipeline::ensure_device(ID3D11Device* device, std::wstring& error) {
    if (device_.Get() == device) {
        if (ready_) return true;
        if (!device_error_.empty()) return error = device_error_, false;
    }
    *this = Pipeline{};
    device_ = device;
    const auto fail = [&](const std::wstring& why) { return error = device_error_ = why, false; };
    if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return fail(L"D3D11 の機能レベル 11_0 未満 (未対応)");
    const struct {
        const char* entry;
        ComPtr<ID3D11ComputeShader>* out;
    } shader_list[] = {{"cs_prefilter", &cs_prefilter_}, {"cs_down", &cs_down_},   {"cs_warp", &cs_warp_},
                       {"cs_upcombine", &cs_upcombine_}, {"cs_shine", &cs_shine_}, {"cs_composite", &cs_composite_}};
    for (const auto& s : shader_list)
        if (!compile_cs(device, s.entry, *s.out, error)) return fail(error);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(GlowConstants);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    HRESULT hr = device->CreateBuffer(&bd, nullptr, &cb_);
    if (FAILED(hr)) return fail(hr_text(L"CreateBuffer(定数)", hr));

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;  // BorderColor は {0,0,0,0} (透明)
    hr = device->CreateSamplerState(&sd, &lin_border_);
    if (FAILED(hr)) return fail(hr_text(L"CreateSamplerState(線形)", hr));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    hr = device->CreateSamplerState(&sd, &point_border_);
    if (FAILED(hr)) return fail(hr_text(L"CreateSamplerState(補間なし)", hr));

    own_state_ = create_own_state(device);
    pool_.reset(device);
    timer_.reset(device);
    ready_ = true;
    return true;
}

void Pipeline::abandon() {
    prepared_ = false;
    base_ = canvas0_ = glow_ = streak_ = wide_ = shine_ = nullptr;
    rays_.clear();
    pool_.clear();
}

void Pipeline::dispatch(ID3D11DeviceContext* ctx, const Pass& pass) {
    ctx->UpdateSubresource(cb_.Get(), 0, nullptr, &pass.c, 0, 0);
    ctx->CSSetShader(pass.cs, nullptr, 0);
    ID3D11Buffer* cb = cb_.Get();
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* s[2] = {lin_border_.Get(), point_border_.Get()};
    ctx->CSSetSamplers(0, 2, s);
    ctx->CSSetShaderResources(0, kSrvCount, pass.srv);
    ctx->CSSetUnorderedAccessViews(0, 2, pass.uav, nullptr);
    ctx->Dispatch(static_cast<UINT>(dispatch_count(pass.width, kGroup)), static_cast<UINT>(dispatch_count(pass.height, kGroup)),
                  1);
    // 次のパスで読む側・書く側が入れ替わるので、毎回外す
    ID3D11ShaderResourceView* no_srv[kSrvCount] = {};
    ID3D11UnorderedAccessView* no_uav[2] = {};
    ctx->CSSetShaderResources(0, kSrvCount, no_srv);
    ctx->CSSetUnorderedAccessViews(0, 2, no_uav, nullptr);
}

PoolTexture* Pipeline::run_layer(ID3D11DeviceContext* ctx, const GlowLayer& layer, const LayerRun& run, std::wstring& error) {
    const int n = layer.levels();
    if (n == 0) return nullptr;
    const Pyramid& pyr = layer.pyramid;
    if (static_cast<int>(pyr.size.size()) != n) return error = L"計画の段の数が合わない", nullptr;
    const int start = std::clamp(layer.start_level, 0, n - 1);
    const int top = std::clamp(std::max(start, run.stop_level), 0, n - 1);
    std::vector<PoolTexture*> lv(static_cast<size_t>(n), nullptr);

    // S16: 段ごとの「光の元が 0 でないかもしれない範囲」。段 0 がキャンバスの段 0 そのものならその範囲から、
    // 作業空間へ写すなら写した先の範囲から求める
    const bool from_canvas = run.level0_from_canvas && !layer.warp.stretched;
    std::vector<PixelRect> rects;
    if (run.src_rect)
        rects = level_rects(pyr, from_canvas ? *run.src_rect : warp_rect(*run.src_rect, layer.warp, run.canvas, pyr.size[0]));
    const bool use_rects = static_cast<int>(rects.size()) == n;
    const int reach = blur_reach(run.kernel);

    // 段 0: 丸いグローだけで変換なしなら、キャンバスの段 0 をそのまま使う。それ以外は作業空間へ写す (1.4.0 と同じ)
    if (from_canvas) {
        if (pyr.size[0].width != run.canvas0->width || pyr.size[0].height != run.canvas0->height)
            return error = L"段 0 の大きさがキャンバスと合わない", nullptr;
        lv[0] = run.canvas0;
    } else {
        lv[0] = pool_.acquire(pyr.size[0].width, pyr.size[0].height, kWorkFormat, error);
        if (!lv[0]) return nullptr;
        Pass p;
        p.cs = cs_warp_.Get();
        p.srv[0] = run.canvas0->srv.Get();
        p.uav[0] = lv[0]->uav.Get();
        set_size(p.c.dst_size, lv[0]);
        p.c.taps = warp_reads(layer.warp);
        p.c.p1[0] = layer.warp.step[0];
        p.c.p1[1] = layer.warp.step[1];
        p.c.p1[2] = layer.warp.smooth;
        set_layer(p.c.l0_m, p.c.l0_c, p.c.l0_s, layer.warp, layer.warp.b, run.canvas);
        if (run.extra_threshold > 0.0f) {
            p.c.flags |= 16;
            p.c.p0[0] = run.extra_threshold;
            p.c.p0[1] = run.threshold_soft;
        }
        if (run.twinkle && run.twinkle->strength > 0.0f) {
            p.c.flags |= 32;
            set_twinkle(p.c, *run.twinkle, run.tw_common);
        }
        if (use_rects) set_act(p.c.act, rects[0]);  // 範囲の外は読む線が全部 0 の所
        p.width = lv[0]->width;
        p.height = lv[0]->height;
        dispatch(ctx, p);
    }

    // 絞り (1.5.0): 段 j までだけ縮め、段 j から外は FFT でまとめて作る。
    // 細かい段で計算するとき (1.10.0) は、FFT を段 jf (< j) でして、段 jf 〜 j - 1 のぼかしを後で足す
    const IrisFine* fine = run.iris && run.fine && run.fine->enabled && run.fine->level >= top ? run.fine : nullptr;
    const IrisPlan* iris = (run.iris && (run.iris->enabled || fine) && run.iris->level >= top && run.iris->level < n) ? run.iris : nullptr;
    if (!iris) fine = nullptr;
    const int last = fine ? std::max(iris->level - 1, fine->level) : iris ? iris->level : n - 1;

    // 縮小 (段は中心に揃えてある。o = 段 i の画素 k に対応する段 i-1 の画素 2k + o のずれ)
    const int down_flags = run.q.down13 ? 2 : 0;
    for (int i = 1; i <= last; ++i) {
        const auto ui = static_cast<size_t>(i);
        lv[ui] = pool_.acquire(pyr.size[ui].width, pyr.size[ui].height, kWorkFormat, error);
        if (!lv[ui]) return nullptr;
        PoolTexture* from = lv[ui - 1];
        Pass p;
        p.cs = cs_down_.Get();
        p.srv[0] = from->srv.Get();
        p.uav[0] = lv[ui]->uav.Get();
        set_size(p.c.src_size, from);
        set_size(p.c.dst_size, lv[ui]);
        p.c.flags = down_flags;
        if (use_rects) set_act(p.c.act, rects[ui]);
        p.c.p1[0] = static_cast<float>(pyr.ox[ui]);
        p.c.p1[1] = static_cast<float>(pyr.oy[ui]);
        p.width = lv[ui]->width;
        p.height = lv[ui]->height;
        dispatch(ctx, p);
        // ダウンサンプリングで使わない段は、次の段を作ったらすぐ手放す
        if (i - 1 < start && from != run.canvas0) TexturePool::release(from);
    }

    // 小さい段から足し上げる (各段のガウスはここで 2 次元のまま読む。S11)
    const int wide_at = std::max(top, n - 3);
    PoolTexture* smaller = nullptr;
    PoolTexture* wide_tex = nullptr;
    int wide_level = wide_at;
    // 段 i のぼかしに、小さい段の足し上げ (smaller。無ければこの段だけ) を足して、smaller にする
    const auto combine = [&](int i) {
        const auto ui = static_cast<size_t>(i);
        PoolTexture* a = lv[ui];
        PoolTexture* acc = pool_.acquire(a->width, a->height, kWorkFormat, error);
        if (!acc) return false;
        Pass p;
        p.cs = cs_upcombine_.Get();
        p.srv[0] = a->srv.Get();
        p.c.flags = run.q.up_tent ? 2 : 0;
        set4(p.c.bk0, run.kernel.bk0);
        set4(p.c.bk1, run.kernel.bk1);
        if (i == 0 && layer.warp.smooth > 0.0f) {  // 1.8.1: 横の広がりは縮める・拡大するときに足す分だけ細くしてある
            p.c.flags |= 16;
            set4(p.c.l0_m, layer.kernel_x.bk0);
            p.c.l0_c[0] = layer.kernel_x.bk1[0];
        }
        if (smaller) {
            p.srv[1] = smaller->srv.Get();
            set_size(p.c.src_size, smaller);
            p.c.flags |= 1;
            // 小さい段の画素の位置 = (この段の画素中心) / 2 - o / 2
            p.c.l1_c[0] = -0.5f * static_cast<float>(pyr.ox[ui + 1]);
            p.c.l1_c[1] = -0.5f * static_cast<float>(pyr.oy[ui + 1]);
        }
        p.uav[0] = acc->uav.Get();
        set_size(p.c.dst_size, a);
        const float pos = i < static_cast<int>(layer.level_pos.size()) ? layer.level_pos[ui] : 1.0f;
        if (run.ca.enabled && pos > 0.0f) {
            // この段のずれ = 全体のずれ × 段の位置 (芯 0 → 外側 1)
            p.c.flags |= 4 | (run.ca.parallel ? 8 : 0);
            {
                float m[4];
                level_uv_map(pyr, i, m);
                p.c.l1_c[2] = static_cast<float>(pyr.cx[0]) * m[0] + m[2];  // この段でのキャンバス中心の uv
                p.c.l1_c[3] = static_cast<float>(pyr.cy[0]) * m[1] + m[3];
            }
            if (run.ca.parallel) {
                // キャンバスの px → 作業空間の px (A) → この段の px (1/2^i) → uv
                const float* m = layer.warp.a;
                const float k = std::ldexp(1.0f, -i);
                p.c.p1[0] = pos * k * (m[0] * run.ca.dx + m[1] * run.ca.dy) / static_cast<float>(a->width);
                p.c.p1[1] = pos * k * (m[2] * run.ca.dx + m[3] * run.ca.dy) / static_cast<float>(a->height);
            } else {
                p.c.p1[2] = pos * run.ca.radial;  // 放射状は段でも同じ率 (A は線形)
            }
        }
        // 絞りの重なりの数を決めたときは、内側の段の重みが違う (1.10.0)
        const auto& w = iris && ui < iris->inner.size() ? iris->inner[ui] : layer.weights_rgb[ui];
        for (int c = 0; c < 3; ++c) p.c.p0[c] = w[static_cast<size_t>(c)];
        if (use_rects) {
            // ぼかしが読む所 (色収差のずれも含めて) が全部範囲の外なら、この段のぼかしは 0
            int bx = reach, by = reach;
            if ((p.c.flags & 4) != 0) {
                const double sx = run.ca.parallel ? std::abs(p.c.p1[0]) : std::abs(p.c.p1[2]);
                const double sy = run.ca.parallel ? std::abs(p.c.p1[1]) : std::abs(p.c.p1[2]);
                double tx = sx * a->width, ty = sy * a->height;
                if (!(tx < 1e6)) tx = 1e6;  // NaN も
                if (!(ty < 1e6)) ty = 1e6;
                bx += static_cast<int>(std::ceil(tx)) + 1;
                by += static_cast<int>(std::ceil(ty)) + 1;
            }
            set_act(p.c.act, expand_rect(rects[ui], bx, by, pyr.size[ui]));
        }
        p.width = a->width;
        p.height = a->height;
        dispatch(ctx, p);
        // 使い終わった段と小さい段の足し上げは次へ回す (広い光は残す)
        if (a != run.canvas0) TexturePool::release(a);
        if (smaller && smaller != wide_tex) TexturePool::release(smaller);
        if (run.wide && i == wide_at) wide_tex = acc;
        smaller = acc;
        return true;
    };
    int from = n - 1;
    if (fine) {
        // 段 j 以上の光を段 jf で作り、段 jf 〜 j - 1 のぼかしと合わせる (1.10.0)
        const int j = iris->level, jf = fine->level;
        PoolTexture* source = fine->canvas ? run.canvas0 : lv[static_cast<size_t>(jf)];
        PoolTexture* shaped = run_fine(ctx, *fine, source, error);
        if (!shaped) return nullptr;
        if (jf >= j && lv[static_cast<size_t>(jf)] != run.canvas0) TexturePool::release(lv[static_cast<size_t>(jf)]);  // この段のぼかしは無い
        for (int i = j - 1; i >= jf; --i)
            if (!combine(i)) return nullptr;
        // 広い光: 段 wide_at が段 jf より外なら、ここで一緒に作る (段 wide_at 〜 j - 1 のぼかし + 絞りの光のうちその割合)
        const bool want_wide = run.wide && wide_at > jf;
        PoolTexture* part = want_wide && wide_at < j ? wide_tex : nullptr;
        PoolTexture* wide_iris = nullptr;
        PoolTexture* sum = merge_fine(ctx, layer, *fine, shaped, smaller, part, run, want_wide ? &wide_iris : nullptr, wide_at, error);
        if (!sum) return nullptr;
        TexturePool::release(shaped);
        if (smaller) TexturePool::release(smaller);
        if (part) TexturePool::release(part);
        smaller = sum;
        wide_tex = want_wide ? wide_iris : (run.wide && wide_at == jf) ? sum : nullptr;
        if (want_wide) wide_level = jf;
        from = jf - 1;
    } else if (iris) {
        // 段 j の足し上げ = 段 j 以上の光を FFT でまとめて作ったもの。広い光の段が j 以上なら、その割合を掛けたものを広い光に
        const int j = iris->level;
        const bool want_wide = run.wide && wide_at >= j;
        PoolTexture* wide_iris = nullptr;
        const PixelRect rect = use_rects ? rects[static_cast<size_t>(j)] : full_rect(pyr.size[static_cast<size_t>(j)]);
        smaller = run_iris(ctx, layer, *iris, lv[static_cast<size_t>(j)], rect, run,
                           (want_wide && wide_at > j) ? &wide_iris : nullptr, wide_at, error);
        if (!smaller) return nullptr;
        if (lv[static_cast<size_t>(j)] != run.canvas0) TexturePool::release(lv[static_cast<size_t>(j)]);
        if (want_wide) {
            wide_tex = wide_at > j ? wide_iris : smaller;
            wide_level = j;
        }
        from = j - 1;
    }
    for (int i = from; i >= top; --i)
        if (!combine(i)) return nullptr;
    if (run.wide) {
        *run.wide = wide_tex;  // top と同じ段なら結果そのもの
        if (run.wide_level) *run.wide_level = wide_level;
    }
    return smaller;
}

bool Pipeline::ensure_iris(std::wstring& error) {
    if (cs_iris_kernel_ && cs_iris_source_ && cs_iris_cols_ && cs_iris_multiply_ && cs_iris_output_ && cs_iris_shift_ && cb_iris_)
        return true;
    if (iris_failed_) return error = notice_, false;
    const struct {
        const char* entry;
        ComPtr<ID3D11ComputeShader>* out;
    } list[] = {{"cs_iris_kernel", &cs_iris_kernel_},     {"cs_iris_source", &cs_iris_source_},
                {"cs_iris_cols", &cs_iris_cols_},         {"cs_iris_multiply", &cs_iris_multiply_},
                {"cs_iris_output", &cs_iris_output_},     {"cs_iris_shift", &cs_iris_shift_}};
    for (const auto& e : list) {
        if (!compile_cs(device_.Get(), shaders::k_iris, "iris.hlsl", e.entry, *e.out, error)) {
            iris_failed_ = true;
            notice_ = L"絞りのシェーダを作れないので、指数で描く: " + error;
            return false;
        }
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(IrisConstants);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const HRESULT hr = device_->CreateBuffer(&bd, nullptr, &cb_iris_);
    if (FAILED(hr)) {
        iris_failed_ = true;
        notice_ = L"絞りの定数を作れないので、指数で描く: " + hr_text(L"CreateBuffer(絞り)", hr);
        return error = notice_, false;
    }
    return true;
}

bool Pipeline::ensure_iris_shape(ID3D11DeviceContext* ctx, const IrisShape* shape, std::uint64_t id, std::wstring& error) {
    shape_srv_ = nullptr;
    if (iris_image_failed_) return error = notice_, false;
    auto fail = [&](const std::wstring& why) {
        notice_ = L"画像の形の絞りを用意できないので、指数で描く: " + why;
        return error = notice_, false;
    };
    if (!shape || shape->empty()) return fail(L"形の表が無い");
    if (!cs_iris_kernel_image_ &&
        !compile_cs(device_.Get(), shaders::k_iris, "iris.hlsl", "cs_iris_kernel_image", cs_iris_kernel_image_, error)) {
        iris_image_failed_ = true;
        return fail(error);
    }
    ++shape_clock_;
    for (auto& t : shape_textures_)
        if (t.id == id) {
            t.used = shape_clock_;
            shape_srv_ = t.srv.Get();
            return true;
        }
    // 丸みを動かすと毎フレーム新しい形になるので、数がそろったら、いちばん長く使っていないものに上書きする
    ShapeTexture* slot = nullptr;
    if (shape_textures_.size() >= kShapeTextures) {
        slot = &*std::min_element(shape_textures_.begin(), shape_textures_.end(),
                                  [](const ShapeTexture& a, const ShapeTexture& b) { return a.used < b.used; });
    } else {
        ShapeTexture t;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kIrisShapeAngles + 1;
        td.Height = kIrisShapeRadii;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = device_->CreateTexture2D(&td, nullptr, &t.tex);
        if (FAILED(hr)) return fail(hr_text(L"CreateTexture2D(絞りの形)", hr));
        hr = device_->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
        if (FAILED(hr)) return fail(hr_text(L"CreateShaderResourceView(絞りの形)", hr));
        shape_textures_.push_back(std::move(t));
        slot = &shape_textures_.back();
    }
    ctx->UpdateSubresource(slot->tex.Get(), 0, nullptr, shape->table.data(), (kIrisShapeAngles + 1) * 2 * sizeof(std::uint16_t), 0);
    slot->id = id;
    slot->used = shape_clock_;
    shape_srv_ = slot->srv.Get();
    return true;
}

PoolTexture* Pipeline::run_iris(ID3D11DeviceContext* ctx, const GlowLayer& layer, const IrisPlan& ip, PoolTexture* src,
                                const PixelRect& rect, const LayerRun& run, PoolTexture** wide_out, int wide_at,
                                std::wstring& error) {
    const int j = ip.level;
    if (!src || src->width != ip.size.width || src->height != ip.size.height) return error = L"絞り: 段の大きさが計画と合わない", nullptr;
    IrisConstants c{};
    c.fft[0] = ip.nx;
    c.fft[1] = ip.ny;
    c.fft[2] = ip.log2x;
    c.fft[3] = ip.log2y;
    c.area[0] = ip.size.width;
    c.area[1] = ip.size.height;
    c.area[2] = ip.extent;
    // S16: 段 0 がキャンバスの段 0 そのもののときは、光の元の周りしか書いていない。その外は読まずに 0
    const PixelRect r = expand_rect(rect, 0, ip.size);  // 段 j の中に切り詰める
    c.rect[0] = r.x0;
    c.rect[1] = r.y0;
    c.rect[2] = r.x1;
    c.rect[3] = r.y1;
    set_iris_form(c, ip);
    set_iris_light(c, ip);
    if (wide_out) {
        const auto ws = iris_wide_scale(ip, wide_at);
        for (int k = 0; k < 3; ++k) c.wide[k] = ws[static_cast<size_t>(k)];
    }
    auto go = [&](ID3D11ComputeShader* cs, PoolTexture* t0, PoolTexture* t1, PoolTexture* u0, PoolTexture* u1, int gx, int gy) {
        run_iris_shader(ctx, cb_iris_.Get(), lin_border_.Get(), cs, c, t0 ? t0->srv.Get() : nullptr, t1 ? t1->srv.Get() : nullptr,
                        u0 ? u0->uav.Get() : nullptr, u1 ? u1->uav.Get() : nullptr, gx, gy);
    };
    PoolTexture* a = pool_.acquire(ip.nx, ip.ny, kFftFormat, error);
    if (!a) return nullptr;
    PoolTexture* kf = pool_.acquire(ip.nx, ip.ny, kFftFormat, error);
    if (!kf) return nullptr;
    if (ip.image) {  // 核: 行 (1.8.0: 画像の形は表を t2 に)
        ctx->CSSetShaderResources(2, 1, &shape_srv_);
        go(cs_iris_kernel_image_.Get(), nullptr, nullptr, a, nullptr, ip.ny, 1);
        ID3D11ShaderResourceView* none = nullptr;
        ctx->CSSetShaderResources(2, 1, &none);
    } else {
        go(cs_iris_kernel_.Get(), nullptr, nullptr, a, nullptr, ip.ny, 1);
    }
    go(cs_iris_cols_.Get(), a, nullptr, kf, nullptr, ip.nx, 1);         // 核: 列
    go(cs_iris_source_.Get(), src, nullptr, a, nullptr, ip.ny, 1);      // 画像: 行
    PoolTexture* sf = pool_.acquire(ip.nx, ip.ny, kFftFormat, error);
    if (!sf) return nullptr;
    go(cs_iris_cols_.Get(), a, nullptr, sf, nullptr, ip.nx, 1);         // 画像: 列
    go(cs_iris_multiply_.Get(), sf, kf, a, nullptr, ip.nx, 1);          // 掛けて列の逆 FFT
    TexturePool::release(sf);
    TexturePool::release(kf);

    // 色収差 (ずらし): 帯の段の位置を光の量で平均したずれ幅で、R と B を読む位置をずらす (cs_upcombine と同じ向き)
    const float pos_r = ip.mean_pos[0], pos_b = ip.mean_pos[2];
    const bool shift = run.ca.enabled && (pos_r > 0.0f || pos_b > 0.0f);
    PoolTexture* out = pool_.acquire(ip.size.width, ip.size.height, kWorkFormat, error);
    if (!out) return nullptr;
    PoolTexture* wide = nullptr;
    if (wide_out) {
        wide = pool_.acquire(ip.size.width, ip.size.height, kWorkFormat, error);
        if (!wide) return nullptr;
    }
    c.flags[0] = (wide && !shift) ? 1 : 0;
    go(cs_iris_output_.Get(), a, nullptr, out, shift ? nullptr : wide, ip.size.height, 1);  // 行の逆 FFT
    TexturePool::release(a);
    if (shift) {
        PoolTexture* moved = pool_.acquire(ip.size.width, ip.size.height, kWorkFormat, error);
        if (!moved) return nullptr;
        c.flags[0] = (wide ? 1 : 0) | (run.ca.parallel ? 2 : 0);
        const Pyramid& pyr = layer.pyramid;
        if (run.ca.parallel) {
            const float* m = layer.warp.a;
            const float k = std::ldexp(1.0f, -j);
            const float du = k * (m[0] * run.ca.dx + m[1] * run.ca.dy) / static_cast<float>(ip.size.width);
            const float dv = k * (m[2] * run.ca.dx + m[3] * run.ca.dy) / static_cast<float>(ip.size.height);
            c.ca[0] = pos_r * du;
            c.ca[1] = pos_r * dv;
            c.ca[2] = pos_b * du;
            c.ca[3] = pos_b * dv;
        } else {
            float mm[4];
            level_uv_map(pyr, j, mm);
            c.ca[0] = pos_r * run.ca.radial;
            c.ca[1] = pos_b * run.ca.radial;
            c.ca[2] = static_cast<float>(pyr.cx[0]) * mm[0] + mm[2];  // 段 j でのキャンバス中心の uv
            c.ca[3] = static_cast<float>(pyr.cy[0]) * mm[1] + mm[3];
        }
        go(cs_iris_shift_.Get(), out, nullptr, moved, wide, dispatch_count(ip.size.width, kGroup),
           dispatch_count(ip.size.height, kGroup));
        TexturePool::release(out);
        out = moved;
    }
    if (wide_out) *wide_out = wide;
    timer_.mark(ctx, L"絞り (FFT)");
    return out;
}

bool Pipeline::ensure_fine(bool image, std::wstring& error) {
    if (!fine_error_.empty()) return error = fine_error_, false;
    const struct {
        const char* entry;
        ComPtr<ID3D11ComputeShader>* out;
    } list[] = {{"cs_fine_fft", &cs_fine_fft_},
                {"cs_fine_multiply", &cs_fine_multiply_},
                {"cs_fine_merge", &cs_fine_merge_},
                {image ? "cs_fine_kernel_image" : "cs_fine_kernel", image ? &cs_fine_kernel_image_ : &cs_fine_kernel_}};
    for (const auto& e : list) {
        if (*e.out || compile_cs(device_.Get(), shaders::k_iris, "iris.hlsl", e.entry, *e.out, error)) continue;
        fine_error_ = error;
        notice_ = L"絞りを元の解像度で計算するシェーダを作れないので、今までの細かさで描く: " + error;
        return false;
    }
    return true;
}

PoolTexture* Pipeline::run_fine(ID3D11DeviceContext* ctx, const IrisFine& f, PoolTexture* src, std::wstring& error) {
    if (!src || src->width < f.source.x1 || src->height < f.source.y1) return error = L"絞り: 段の大きさが計画と合わない", nullptr;
    const IrisPlan& ip = f.plan;
    IrisConstants c{};
    c.fft[0] = ip.nx;
    c.fft[1] = ip.ny;
    set_iris_form(c, ip);
    set_iris_light(c, ip);
    set4(c.map, f.map);
    auto go = [&](ID3D11ComputeShader* cs, PoolTexture* t0, PoolTexture* t1, PoolTexture* u0, int gx, int gy) {
        run_iris_shader(ctx, cb_iris_.Get(), lin_border_.Get(), cs, c, t0 ? t0->srv.Get() : nullptr, t1 ? t1->srv.Get() : nullptr,
                        u0->uav.Get(), nullptr, gx, gy);
    };
    // 1 回分の FFT。flags は cs_fine_fft の ir_flags.x。入力の番号 i は画像の (i + in_shift) mod N 番目 (in_count 個まで)、
    // 出力の番号 i は画像の (i + out_shift) mod N 番目 (out_count 個まで)
    struct Line {
        int flags, lines, in_shift, in_count, out_shift, out_count;
    };
    auto fft = [&](const Line& l, PoolTexture* from, PoolTexture* to) {
        const bool cols = (l.flags & 1) != 0, level = (l.flags & 4) != 0;
        c.flags[0] = l.flags;
        c.line_in[0] = l.in_shift;
        c.line_in[1] = l.in_count;
        c.line_in[2] = level ? f.source.x0 : 0;
        c.line_in[3] = level ? f.source.y0 : 0;
        c.line_out[0] = l.out_shift;
        c.line_out[1] = l.out_count;
        c.line_out[2] = cols ? f.split_y : f.split_x;
        go(cs_fine_fft_.Get(), from, nullptr, to, c.line_out[2], l.lines);
    };
    PoolTexture* t[3] = {};
    for (auto& x : t)
        if (x = pool_.acquire(ip.nx, ip.ny, kFftFormat, error); !x) return nullptr;

    // 核: 中心を画素 (left, up) に置いて描き、行 → 列の FFT
    const int kw = f.left + f.right + 1, kh = f.up + f.down + 1;
    c.line_in[0] = f.left;
    c.line_in[1] = f.up;
    c.line_in[2] = kw;
    c.line_in[3] = kh;
    if (ip.image) ctx->CSSetShaderResources(2, 1, &shape_srv_);
    go(ip.image ? cs_fine_kernel_image_.Get() : cs_fine_kernel_.Get(), nullptr, nullptr, t[0], dispatch_count(kw, kGroup),
       dispatch_count(kh, kGroup));
    if (ip.image) {
        ID3D11ShaderResourceView* none = nullptr;
        ctx->CSSetShaderResources(2, 1, &none);
    }
    fft({0, kh, f.left, kw, 0, ip.nx}, t[0], t[1]);
    fft({1, ip.nx, f.up, kh, 0, ip.ny}, t[1], t[2]);
    // 画像: 光の元の範囲だけを読む
    const int sw = f.source.x1 - f.source.x0, sh = f.source.y1 - f.source.y0;
    fft({4, sh, 0, sw, 0, ip.nx}, src, t[0]);
    fft({1, ip.nx, 0, sh, 0, ip.ny}, t[0], t[1]);
    // 掛けて、列 → 行の逆 FFT。光の届く範囲だけを書く
    c.fine[1] = f.whole ? 0.0f : static_cast<float>(f.density);
    go(cs_fine_multiply_.Get(), t[1], t[2], t[0], dispatch_count(ip.nx, kGroup), dispatch_count(ip.ny / 2 + 1, kGroup));
    TexturePool::release(t[2]);
    const int ow = f.out.x1 - f.out.x0, oh = f.out.y1 - f.out.y0;
    PoolTexture* out = pool_.acquire(ow, oh, kWorkFormat, error);
    if (!out) return nullptr;
    fft({1 | 2, ip.nx, 0, ip.ny, f.source.y0 - f.out.y0, oh}, t[0], t[1]);
    c.fine[0] = 1.0f / (static_cast<float>(ip.nx) * static_cast<float>(ip.ny));
    fft({2 | 8, oh, 0, ip.nx, f.source.x0 - f.out.x0, ow}, t[1], out);
    TexturePool::release(t[0]);
    TexturePool::release(t[1]);
    timer_.mark(ctx, L"絞り (FFT)");
    return out;
}

PoolTexture* Pipeline::merge_fine(ID3D11DeviceContext* ctx, const GlowLayer& layer, const IrisFine& f, PoolTexture* shaped,
                                  PoolTexture* inner, PoolTexture* part, const LayerRun& run, PoolTexture** wide_out, int wide_at,
                                  std::wstring& error) {
    const IrisPlan& ip = f.plan;
    const Pyramid& pyr = layer.pyramid;
    PoolTexture* out = pool_.acquire(f.size.width, f.size.height, kWorkFormat, error);
    if (!out) return nullptr;
    PoolTexture* wide = nullptr;
    if (wide_out && !(wide = pool_.acquire(f.size.width, f.size.height, kWorkFormat, error))) return nullptr;
    IrisConstants c{};
    c.area[0] = f.size.width;
    c.area[1] = f.size.height;
    c.rect[0] = f.out.x0;
    c.rect[1] = f.out.y0;
    c.rect[2] = f.out.x1;
    c.rect[3] = f.out.y1;
    c.flags[0] = (wide ? 1 : 0) | (run.ca.parallel ? 2 : 0) | (inner ? 8 : 0) | (f.canvas ? 16 : 0) | (part ? 32 : 0);
    // この段の px → 作業空間の段 0 の px → 段の uv
    float same[4], uv[4];
    level_uv_map(pyr, f.level, same);
    const float w = static_cast<float>(f.size.width), h = static_cast<float>(f.size.height);
    if (f.canvas) {
        float unused[4];
        set_layer(c.map, c.mid, unused, layer.warp, layer.warp.a, run.canvas);
        set4(c.uv1, same);
    }
    if (wide) {
        const auto ws = iris_wide_scale(ip, wide_at);
        for (int k = 0; k < 3; ++k) c.wide[k] = ws[static_cast<size_t>(k)];
        level_uv_map(pyr, wide_at, uv);
        // 位置がこの段の px のときは、段 0 の px に直す分も入れる (段 0 の px = (位置 / 大きさ - same.zw) / same.xy)
        const float kx = f.canvas ? 1.0f : 1.0f / (w * same[0]), ky = f.canvas ? 1.0f : 1.0f / (h * same[1]);
        c.uv2[0] = uv[0] * kx;
        c.uv2[1] = uv[1] * ky;
        c.uv2[2] = uv[2] - (f.canvas ? 0.0f : same[2] / same[0] * uv[0]);
        c.uv2[3] = uv[3] - (f.canvas ? 0.0f : same[3] / same[1] * uv[1]);
    }
    // 色収差 (ずらし): run_iris と同じ (帯の段の位置を光の量で平均したずれ幅)
    const float pos_r = ip.mean_pos[0], pos_b = ip.mean_pos[2];
    if (run.ca.enabled && (pos_r > 0.0f || pos_b > 0.0f)) {
        c.flags[0] |= 4;
        if (run.ca.parallel) {
            const float* m = layer.warp.a;
            const float k = std::ldexp(1.0f, -f.level);
            const float dx = f.canvas ? run.ca.dx : k * (m[0] * run.ca.dx + m[1] * run.ca.dy);
            const float dy = f.canvas ? run.ca.dy : k * (m[2] * run.ca.dx + m[3] * run.ca.dy);
            c.ca[0] = pos_r * dx;
            c.ca[1] = pos_r * dy;
            c.ca[2] = pos_b * dx;
            c.ca[3] = pos_b * dy;
        } else {
            c.ca[0] = pos_r * run.ca.radial;
            c.ca[1] = pos_b * run.ca.radial;
            c.ca[2] = f.canvas ? 0.5f * static_cast<float>(run.canvas.width) : (static_cast<float>(pyr.cx[0]) * same[0] + same[2]) * w;
            c.ca[3] = f.canvas ? 0.5f * static_cast<float>(run.canvas.height) : (static_cast<float>(pyr.cy[0]) * same[1] + same[3]) * h;
        }
    }
    if (part) {
        ID3D11ShaderResourceView* third = part->srv.Get();
        ctx->CSSetShaderResources(2, 1, &third);
    }
    run_iris_shader(ctx, cb_iris_.Get(), lin_border_.Get(), cs_fine_merge_.Get(), c, shaped->srv.Get(), inner ? inner->srv.Get() : nullptr,
                    out->uav.Get(), wide ? wide->uav.Get() : nullptr, dispatch_count(f.size.width, kGroup), dispatch_count(f.size.height, kGroup));
    if (part) {
        ID3D11ShaderResourceView* none = nullptr;
        ctx->CSSetShaderResources(2, 1, &none);
    }
    if (wide_out) *wide_out = wide;
    return out;
}

bool Pipeline::make_srv(ID3D11Texture2D* tex, ComPtr<ID3D11ShaderResourceView>& srv, const wchar_t* what,
                        std::wstring& error) {
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    if (d.SampleDesc.Count != 1 || !(d.BindFlags & D3D11_BIND_SHADER_RESOURCE))
        return error = std::wstring(what) + L"の画像をシェーダで読めない", false;
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = typed_format(d.Format);
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v.Texture2D.MipLevels = 1;
    const HRESULT hr = device_->CreateShaderResourceView(tex, &v, &srv);
    if (FAILED(hr)) return error = hr_text((std::wstring(L"CreateShaderResourceView(") + what + L")").c_str(), hr), false;
    return true;
}

bool Pipeline::make_dst_uav(ID3D11Texture2D* dst, Size canvas, ComPtr<ID3D11UnorderedAccessView>& uav, std::wstring& error) {
    D3D11_TEXTURE2D_DESC dd{};
    dst->GetDesc(&dd);
    if (static_cast<int>(dd.Width) != canvas.width || static_cast<int>(dd.Height) != canvas.height)
        return error = L"書き込み先の大きさが余白付きの大きさと違う", false;
    if (!(dd.BindFlags & D3D11_BIND_UNORDERED_ACCESS)) return error = L"書き込み先に UAV を作れない (bind に UAV が無い)", false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = typed_format(dd.Format);
    ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    const HRESULT hr = device_->CreateUnorderedAccessView(dst, &ud, &uav);
    if (FAILED(hr)) return error = hr_text(L"CreateUnorderedAccessView(書き込み先)", hr), false;
    return true;
}

bool Pipeline::prepare(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error) {
    for (;;) {
        if (prepare_layers(src, params, error)) return true;
        abandon();
        // 絞りを元の解像度で計算しようとしていたなら、GPU のメモリが足りないかもしれない。もっと小さい FFT でやり直す (1.10.0)。
        // 上限は下がるだけなので、いずれ今までの計算になる
        if (!fine_.enabled) return false;
        fine_limit_ = static_cast<double>(fine_.plan.nx) * fine_.plan.ny - 1.0;
        notice_ = L"絞りを元の解像度で計算できないので、少し粗く計算する: " + error;
        error.clear();
    }
}

bool Pipeline::prepare_layers(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error) {
    prepared_ = false;
    base_ = canvas0_ = glow_ = streak_ = wide_ = shine_ = nullptr;
    rays_.clear();
    fine_ = {};
    glow_canvas_ = false;
    if (!src) return error = L"元画像のテクスチャが null", false;
    ComPtr<ID3D11Device> device;
    src->GetDevice(&device);
    if (!ensure_device(device.Get(), error)) return false;

    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    ComPtr<ID3D11ShaderResourceView> src_srv;
    if (!make_srv(src, src_srv, L"元画像", error)) return false;

    plan_ = params.plan;
    cs_ = params.cs;
    twinkle_ = params.twinkle;
    shine_cx_ = params.shine_cx;
    shine_cy_ = params.shine_cy;
    const GlowPlan& plan = plan_;
    const int sw = static_cast<int>(sd.Width), sh = static_cast<int>(sd.Height);
    const Size canvas = plan.canvas;
    if (canvas != expanded_size({sw, sh}, plan.margin)) return error = L"計画の大きさと元画像の大きさが合わない", false;
    const bool any_light = !plan.main.empty() || !plan.streak.empty() || !plan.rays.empty() || params.shine;

    ComPtr<ID3D11ShaderResourceView> mask_srv, ibg_srv;
    if (params.mask && !make_srv(params.mask, mask_srv, L"入力マスク", error)) return false;
    if (!params.edge && params.ibg_mode != 0 && params.ibg && !make_srv(params.ibg, ibg_srv, L"画像ベースグロー", error)) return false;

    pool_.begin_frame(params.owner);
    base_ = pool_.acquire(sw, sh, kWorkFormat, error);
    if (!base_) return false;
    // キャンバスの段 0 (光の元) は光があるときだけ作る (1.4.0 と同じ。光が無いと「グローの入力」の表示は黒)。
    // 丸いグローの段 0 を兼ねるときは、その大きさ (偶数に揃える。キャンバスは左上に置く)
    const bool shared_level0 = plan.main_only && !plan.main.empty() && !plan.main.warp.stretched;
    const Size c0 = shared_level0 ? plan.main.pyramid.size[0] : canvas;
    if (any_light) {
        canvas0_ = pool_.acquire(c0.width, c0.height, kWorkFormat, error);
        if (!canvas0_) return false;
    }

    // S16: 光の元 (キャンバスの段 0) が 0 でないかもしれない範囲 = 元画像を置いた所 (+ 輪郭の太さ)。
    // 画像ベースグローの置き換え・加算は元画像の外にも光の元を作るので全体
    PixelRect src_rect = full_rect(c0);
    if (!(ibg_srv && (params.ibg_mode == 1 || params.ibg_mode == 3))) {
        int e = 1;
        if (params.edge) {
            const float w = std::isfinite(params.edge_width) ? std::clamp(params.edge_width, 0.5f, 1e4f) : 1e4f;
            e = static_cast<int>(std::ceil(w)) + 2;
        }
        src_rect = expand_rect(PixelRect{plan.margin.x, plan.margin.y, plan.margin.x + sw, plan.margin.y + sh}, e, c0);
    }
    // 丸いグローの段 0 = キャンバスの段 0 そのもの (写す処理を省く)。縦横比・角度なしで大きさが同じとき。
    // 丸いグローだけのときは上で大きさを合わせてある。光条・筋があるときはキャンバスが偶数の大きさのとき (S16)
    const bool share0 = any_light && !plan.main.empty() && !plan.main.warp.stretched && plan.main.pyramid.size[0] == c0;
    const bool shared_rects = share0;
    src_rect_ = src_rect;
    fuse_act_ = shared_rects ? expand_rect(src_rect, blur_reach(plan.kernel), c0) : full_rect(Size{1 << 20, 1 << 20});
    // 前処理が書く範囲: 光の元を読むのが丸いグローだけ (光芒なし) なら、元画像の周り (+ 読む所の余裕) だけを書く。
    // 丸いグローが光の元を読むのは、段 1 の縮小と段 0 のぼかしだけ (どこまで読むかは write_guard)
    // (光条・筋・光芒・グローの入力の表示は光の元のどこでも読むので、そのときは全体を書く)
    const PixelRect write_rect = (shared_rects && plan.main_only && !params.shine) ? expand_rect(src_rect, write_guard(plan.kernel), c0)
                                                                                    : full_rect(Size{1 << 20, 1 << 20});
    // 絞りを細かい段で計算する (1.10.0)。段 0 で計算するなら、段 0 のぼかしもその前に要るので、合成では作らない
    if (any_light && !plan.main.empty() && plan.iris_detail != IrisDetail::Auto) {
        const GlowLayer& l = plan.main;
        fine_ = make_iris_fine(plan, level_rects(l.pyramid, share0 ? src_rect : warp_rect(src_rect, l.warp, canvas, l.pyramid.size[0])),
                               src_rect, fine_limit_);
        std::wstring why;
        if (fine_.enabled && !ensure_fine(plan.iris.image, why)) fine_ = {};
        if (fine_.enabled && fine_.level == 0) plan_.fuse_level0 = false;
    }

    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (params.measure) timer_.begin_frame(ctx.Get());
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        guard_mode_ = guard.mode();

        // 前処理: base とキャンバスの段 0 (縦横比・角度なしなら、これが丸いグローの段 0 になる。S8)。
        // 光が無いときは base (元画像の写し) だけなので、元画像の大きさだけ動かす (1.8.2)
        Pass pre;
        pre.cs = cs_prefilter_.Get();
        pre.srv[0] = src_srv.Get();
        pre.uav[0] = base_->uav.Get();
        pre.uav[1] = canvas0_ ? canvas0_->uav.Get() : nullptr;
        set_size(pre.c.src_size, sw, sh);
        const Size pre_size = canvas0_ ? c0 : Size{sw, sh};
        set_size(pre.c.dst_size, pre_size.width, pre_size.height);
        if (canvas0_) {
            pre.c.offset[0] = plan.margin.x;
            pre.c.offset[1] = plan.margin.y;
        }
        pre.c.p0[0] = params.threshold;
        pre.c.p0[1] = params.threshold_soft;
        pre.c.p0[2] = params.saturation_bias;
        int flags = std::clamp(params.threshold_mode, 0, 2) << 9;
        if (mask_srv) {
            pre.srv[1] = mask_srv.Get();
            flags |= 64 | (params.mask_luma ? 128 : 0) | (params.mask_invert ? 256 : 0);
            set4(pre.c.l1_m, params.mask_map.m);
            set4(pre.c.l1_c, params.mask_map.c);
            set4(pre.c.l1_s, params.mask_map.s);
        }
        if (params.edge) {
            flags |= (1 << 14) | (std::clamp(params.ibg_mode, 1, 3) << 12);
            pre.c.edge_p[0] = params.edge_width;
            pre.c.edge_p[1] = static_cast<float>(std::clamp(params.edge_pos, 0, 2));
        } else if (ibg_srv) {
            pre.srv[2] = ibg_srv.Get();
            flags |= std::clamp(params.ibg_mode, 0, 3) << 12;
            set4(pre.c.l0_m, params.ibg_map.m);
            set4(pre.c.l0_c, params.ibg_map.c);
            set4(pre.c.l0_s, params.ibg_map.s);
        }
        if (params.pmask.on_source) set_pmask(pre.c, flags, params.pmask);
        pre.c.flags = flags;
        if (canvas0_) {
            set_act(pre.c.act, src_rect);
            set_act(pre.c.wr, write_rect);
        }
        set_color_space(pre.c, cs_);
        pre.width = pre_size.width;
        pre.height = pre_size.height;
        dispatch(ctx.Get(), pre);
        timer_.mark(ctx.Get(), L"前処理");

        LayerRun run;
        run.canvas0 = canvas0_;
        run.canvas = canvas;
        run.q = plan.quality;
        run.kernel = plan.kernel;
        run.cs = cs_;
        run.tw_common = params.twinkle;
        run.ca = params.ca;  // 色収差 (ずらし) は筋・光条にもかける
        run.src_rect = &src_rect_;
        if (any_light && !plan.main.empty()) {
            LayerRun m = run;
            m.stop_level = plan.fuse_level0 ? 1 : 0;
            if (plan.iris.enabled || fine_.enabled) {
                // 絞り (1.5.0): シェーダを作れなければ、指数 (段と重みは同じ) で描く
                std::wstring iris_error;
                if (ensure_iris(iris_error) &&
                    (!plan.iris.image || ensure_iris_shape(ctx.Get(), params.iris_shape, params.iris_shape_id, iris_error))) {
                    m.iris = &plan.iris;
                    if (fine_.enabled) m.fine = &fine_;
                }
            }
            glow_canvas_ = m.fine && fine_.canvas;
            weight0_ = m.iris && !plan.iris.inner.empty() ? plan.iris.inner[0] : plan.main.weights_rgb[0];
            m.level0_from_canvas = share0;
            if (params.wide) {
                m.wide = &wide_;
                m.wide_level = &wide_level_;
            }
            glow_ = run_layer(ctx.Get(), plan.main, m, error);
            if (!glow_) return false;
            glow_level_ = plan.fuse_level0 ? 1 : std::clamp(plan.main.start_level, 0, plan.main.levels() - 1);
            timer_.mark(ctx.Get(), L"グロー");
        }
        if (!plan.streak.empty()) {
            LayerRun st = run;
            st.extra_threshold = params.streak_threshold;
            st.threshold_soft = params.threshold_soft;
            st.twinkle = &params.streak_twinkle;
            streak_ = run_layer(ctx.Get(), plan.streak, st, error);
            if (!streak_) return false;
            timer_.mark(ctx.Get(), L"筋");
        }
        if (!plan.rays.empty()) {
            LayerRun rr = run;
            rr.extra_threshold = params.rays_threshold;
            rr.threshold_soft = params.threshold_soft;
            rr.twinkle = &params.rays_twinkle;
            for (const auto& layer : plan.rays) {
                PoolTexture* t = run_layer(ctx.Get(), layer, rr, error);
                if (!t) return false;
                rays_.push_back(t);
            }
            timer_.mark(ctx.Get(), L"光条");
        }
        if (params.shine) {
            // 光芒 (S13): 縮めた大きさで、中心へ向かって読む放射状のぼかしを 3 回重ねる
            const ShineAxis gx = shine_w_ = shine_axis(canvas.width, plan.base_canvas.width, params.shine_div);
            const ShineAxis gy = shine_h_ = shine_axis(canvas.height, plan.base_canvas.height, params.shine_div);
            const float span[2] = {static_cast<float>(gx.size * gx.pitch), static_cast<float>(gy.size * gy.pitch)};
            PoolTexture* from = canvas0_;
            for (int k = 0; k < kShinePasses; ++k) {
                PoolTexture* to = pool_.acquire(gx.size, gy.size, kWorkFormat, error);
                if (!to) return false;
                Pass p;
                p.cs = cs_shine_.Get();
                p.srv[0] = from->srv.Get();
                p.uav[0] = to->uav.Get();
                set_size(p.c.dst_size, to);
                p.c.taps = kShineTaps;
                p.c.shine_a[0] = params.shine_cx - static_cast<float>(gx.origin);
                p.c.shine_a[1] = params.shine_cy - static_cast<float>(gy.origin);
                p.c.shine_a[2] = params.shine_passes[static_cast<size_t>(k)].step;
                p.c.shine_a[3] = params.shine_passes[static_cast<size_t>(k)].decay;
                p.c.shine_b[0] = span[0];
                p.c.shine_b[1] = span[1];
                // 読む画像の uv / キャンバスの px。1 回目はキャンバスの段 0 (偶数に揃えてあることがある) を読む
                p.c.shine_b[2] = 1.0f / (k == 0 ? static_cast<float>(canvas0_->width) : span[0]);
                p.c.shine_b[3] = 1.0f / (k == 0 ? static_cast<float>(canvas0_->height) : span[1]);
                if (k == 0) {
                    p.c.p1[0] = static_cast<float>(gx.origin);
                    p.c.p1[1] = static_cast<float>(gy.origin);
                }
                if (k == 0 && params.shine_threshold > 0.0f) {
                    p.c.flags |= 16;
                    p.c.p0[0] = params.shine_threshold;
                    p.c.p0[1] = params.threshold_soft;
                }
                p.width = to->width;
                p.height = to->height;
                dispatch(ctx.Get(), p);
                if (from != canvas0_) TexturePool::release(from);
                from = to;
            }
            shine_ = from;
            timer_.mark(ctx.Get(), L"光芒");
        }
    }
    prepared_ = true;
    return true;
}

bool Pipeline::present(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error) {
    if (composite(dst, params, error)) return true;
    abandon();
    return false;
}

bool Pipeline::composite(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error) {
    if (!prepared_ || !base_) return error = L"prepare が済んでいない", false;
    prepared_ = false;
    if (!dst) return error = L"書き込み先のテクスチャが null", false;
    ComPtr<ID3D11Device> device;
    dst->GetDevice(&device);
    if (device.Get() != device_.Get()) return error = L"元画像と書き込み先のデバイスが違う", false;

    const GlowPlan& plan = plan_;
    const Size canvas = plan.canvas;
    ComPtr<ID3D11UnorderedAccessView> dst_uav;
    if (!make_dst_uav(dst, canvas, dst_uav, error)) return false;

    // レンズダートの画像を読めなければ、ダートなしで描く (ここでやめると、広げた後の空の画像が残ってオブジェクトが消える。1.8.2)
    ComPtr<ID3D11ShaderResourceView> dirt_srv;
    if (params.dirt_mode == 2 && params.dirt) make_srv(params.dirt, dirt_srv, L"レンズダート", error);

    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        guard_mode_ = guard.mode();
        Pass p;
        GlowConstants& c = p.c;
        p.cs = cs_composite_.Get();
        p.srv[0] = base_->srv.Get();
        p.srv[1] = glow_ ? glow_->srv.Get() : nullptr;  // 光なしなら null (読むと 0)
        p.uav[0] = dst_uav.Get();
        set_size(c.src_size, base_);
        set_size(c.dst_size, canvas.width, canvas.height);
        c.offset[0] = plan.margin.x;
        c.offset[1] = plan.margin.y;
        set_color_space(c, cs_);
        int flags = (params.glow_only ? 1 : 0) | (std::clamp(params.tint_mode, 0, 3) << 11);
        set4(c.tint, params.tint);
        flags |= (std::clamp(params.blend, 0, 2) << 15) | (params.view_input ? (1 << 17) : 0) | (params.unmult ? 0 : (1 << 18)) |
                 (params.dither ? (1 << 21) : 0) | (std::clamp(params.range, 0, 2) << 28);
        c.out_p[0] = static_cast<float>(std::clamp(params.tonemap, 0, 8));
        c.out_p[1] = std::clamp(params.tonemap_strength, 0.0f, 1.0f);
        c.out_p[2] = std::clamp(params.dirt_inherit, 0.0f, 1.0f);
        c.out_p[3] = static_cast<float>(params.show);
        c.p0[0] = std::clamp(params.source_opacity, 0.0f, 1.0f);
        c.p0[2] = params.gain;
        if (params.flicker_source) {
            flags |= 1 << 30;
            c.p0[3] = params.source_flicker;
        }
        if (!params.pmask.on_source) set_pmask(c, flags, params.pmask);

        // 丸いグロー: 段の uv = 段 0 の px × l0_s.xy + l0_s.zw
        if (!glow_) {
            // 丸いグローなし (tex1 は空)。読み方は等倍のまま (1.4.0 と同じ値)
            c.l0_m[0] = c.l0_m[3] = 1.0f;
            c.l0_c[0] = static_cast<float>(canvas.width) * 0.5f;
            c.l0_c[1] = static_cast<float>(canvas.height) * 0.5f;
            c.l0_s[0] = c.l0_s[1] = 1.0f;
            c.l0_s[2] = 1.0f / static_cast<float>(canvas.width);
            c.l0_s[3] = 1.0f / static_cast<float>(canvas.height);
        }
        if (glow_ && glow_canvas_) {  // キャンバスの上で計算した絞り (1.10.0): 画素中心をそのまま読む
            c.l0_m[0] = c.l0_m[3] = 1.0f;
            c.l0_s[0] = 1.0f / static_cast<float>(canvas.width);
            c.l0_s[1] = 1.0f / static_cast<float>(canvas.height);
        } else if (glow_) {
            set_read(c.l0_m, c.l0_c, c.l0_s, plan.main, glow_level_, canvas);
            if (plan.fuse_level0) {
                // 段 0 をここで作る (S14): tex13 = 段 0 (= キャンバスの段 0)、tex1 = 段 1 の足し上げ
                flags |= 1 << 10;
                p.srv[13] = canvas0_->srv.Get();
                const auto& pyr = plan.main.pyramid;
                c.fuse_a[0] = static_cast<float>(pyr.size[0].width);
                c.fuse_a[1] = static_cast<float>(pyr.size[0].height);
                c.fuse_a[2] = -0.5f * static_cast<float>(pyr.ox[1]);
                c.fuse_a[3] = -0.5f * static_cast<float>(pyr.oy[1]);
                c.fuse_b[0] = static_cast<float>(pyr.size[1].width);
                c.fuse_b[1] = static_cast<float>(pyr.size[1].height);
                c.fuse_b[2] = plan.quality.up_tent ? 1.0f : 0.0f;
                for (int i = 0; i < 3; ++i) c.fuse_w[i] = weight0_[static_cast<size_t>(i)];
                set4(c.bk0, plan.kernel.bk0);
                set4(c.bk1, plan.kernel.bk1);
                set_act(c.act, fuse_act_);  // S16: 段 0 の光の元が 0 の所はぼかしを読まない
            } else if (glow_level_ > 0) {
                // 縮めた段から: 補間なし (ブロック) か、3 次 B スプラインでなめらかに (S11)
                flags |= params.blocky ? 4 : (1 << 13);
                if (!params.blocky) {
                    const auto& top = plan.main.pyramid.size[static_cast<size_t>(glow_level_)];
                    c.tex_sz[0] = static_cast<float>(top.width);
                    c.tex_sz[1] = static_cast<float>(top.height);
                }
            }
        }
        if (streak_) {
            flags |= 8;
            p.srv[2] = streak_->srv.Get();
            set_read(c.l1_m, c.l1_c, c.l1_s, plan.streak, plan.streak.start_level, canvas);
            for (int i = 0; i < 3; ++i) c.streak_color[i] = params.streak_color[i];
            if (plan.streak.warp.smooth > 0.0f) {  // なめらかに拡大する (1.8.1)
                c.streak_color[3] = plan.streak.warp.smooth;
                c.p0[1] = static_cast<float>(streak_->width);
            }
        }
        const int nr = std::min(static_cast<int>(rays_.size()), kMaxRayLines);
        if (nr > 0) {
            flags |= nr << 6;
            for (int i = 0; i < nr; ++i) {
                const auto ui = static_cast<size_t>(i);
                p.srv[6 + i] = rays_[ui]->srv.Get();
                set_read(c.ray_m[i], c.ray_c[i], c.ray_s[i], plan.rays[ui], plan.rays[ui].start_level, canvas);
            }
            for (int i = 0; i < 3; ++i) c.rays_color[i] = params.rays_color[i];
        }
        if (shine_) {
            flags |= 1 << 9;
            p.srv[12] = shine_->srv.Get();
            c.shine_b[0] = static_cast<float>(shine_w_.origin);
            c.shine_b[1] = static_cast<float>(shine_h_.origin);
            c.shine_b[2] = static_cast<float>(shine_w_.size * shine_w_.pitch);
            c.shine_b[3] = static_cast<float>(shine_h_.size * shine_h_.pitch);
            c.shine_c[0] = shine_cx_;
            c.shine_c[1] = shine_cy_;
            c.shine_c[2] = std::clamp(params.shine_mura, 0.0f, 1.0f);
            c.shine_c[3] = std::max(params.shine_mura_count, 1.0f);
            c.shine_d[0] = params.shine_mura_time;
            c.shine_d[1] = params.shine_seed;
            c.shine_d[2] = static_cast<float>(shine_->width);
            c.shine_d[3] = static_cast<float>(shine_->height);
            for (int i = 0; i < 3; ++i) c.shine_color[i] = params.shine_color[i];
        }
        // 汚れの模様 (画像か自動生成) と、それに掛ける広い光。確認用の表示 (1.9.0) では、片方だけでも使う
        const bool pattern = params.dirt_mode == 1 || (params.dirt_mode == 2 && dirt_srv);
        if (wide_ && (pattern || params.show == 5)) {
            flags |= 1 << 22;
            p.srv[5] = wide_->srv.Get();
            if (glow_canvas_) set4(c.p1, c.l0_s);  // 広い光もキャンバスの上にある
            else level_uv_map(plan.main.pyramid, wide_level_, c.p1);
            if (wide_level_ > 0) {
                // 縮めた段から: 3 次 B スプラインでなめらかに拡大 (S11)
                flags |= 1 << 14;
                c.tex_sz[2] = static_cast<float>(wide_->width);
                c.tex_sz[3] = static_cast<float>(wide_->height);
            }
            c.dirt_q[0] = params.dirt_range_gain;
            c.dirt_q[1] = 1.0f / std::max(params.dirt_range_gamma, 0.01f);
            c.dirt_q[3] = (params.dirt_range_gain != 1.0f || params.dirt_range_gamma != 1.0f) ? 1.0f : 0.0f;
        }
        if (pattern) {
            if (params.dirt_mode == 1) flags |= 1 << 23;
            p.srv[4] = dirt_srv.Get();
            c.dirt_q[2] = params.dirt_repeat ? 1.0f : 0.0f;
            set4(c.dirt_m, params.dirt_map.m);
            set4(c.dirt_c, params.dirt_map.c);
            set4(c.dirt_s, params.dirt_map.s);
            if (params.dirt_mode == 1) {
                // 自動生成はキャンバス中心からの位置で作る
                c.dirt_c[0] = static_cast<float>(canvas.width) * 0.5f;
                c.dirt_c[1] = static_cast<float>(canvas.height) * 0.5f;
            }
            c.dirt_p[0] = params.dirt_strength;
            c.dirt_p[1] = params.dirt_seed;
            c.dirt_p[2] = params.dirt_size;
            if (params.dirt_twinkle.strength > 0.0f) {
                flags |= 1 << 24;
                set_twinkle(c, params.dirt_twinkle, twinkle_);
            }
        }
        p.srv[3] = params.view_input && canvas0_ ? canvas0_->srv.Get() : nullptr;
        c.flags = flags;
        p.width = canvas.width;
        p.height = canvas.height;
        dispatch(ctx.Get(), p);
        timer_.mark(ctx.Get(), L"書き込み");
    }
    timer_.end_frame(ctx.Get());
    base_ = canvas0_ = glow_ = streak_ = wide_ = shine_ = nullptr;
    rays_.clear();
    pool_.end_frame(kTrimAge);
    return true;
}

bool Pipeline::read_pixel(ID3D11Texture2D* src, int x, int y, float rgba[4], std::wstring& error) {
    if (!src) return error = L"null", false;
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    if (typed_format(sd.Format) != DXGI_FORMAT_R16G16B16A16_FLOAT) return error = L"形式が R16G16B16A16_FLOAT でない", false;
    if (x < 0 || y < 0 || x >= static_cast<int>(sd.Width) || y >= static_cast<int>(sd.Height)) return error = L"範囲外", false;
    // シェーダのコンパイルとは切り離す (診断はシェーダが失敗していても動くように)
    ComPtr<ID3D11Device> device;
    src->GetDevice(&device);
    if (!device) return error = L"デバイスを取れない", false;
    D3D11_TEXTURE2D_DESC cur{};
    if (staging_) staging_->GetDesc(&cur);
    ComPtr<ID3D11Device> staging_device;
    if (staging_) staging_->GetDevice(&staging_device);
    if (!staging_ || cur.Format != sd.Format || staging_device.Get() != device.Get()) {
        staging_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = 1;
        td.MipLevels = td.ArraySize = 1;
        td.Format = sd.Format;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        const HRESULT hr = device->CreateTexture2D(&td, nullptr, &staging_);
        if (FAILED(hr)) return error = hr_text(L"CreateTexture2D(staging)", hr), false;
    }
    ComPtr<ID3D11DeviceContext> ctx;
    device->GetImmediateContext(&ctx);
    D3D11_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0, static_cast<UINT>(x + 1), static_cast<UINT>(y + 1), 1};
    ctx->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, src, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = ctx->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) return error = hr_text(L"Map(staging)", hr), false;
    std::uint16_t h[4];
    std::memcpy(h, m.pData, sizeof(h));
    ctx->Unmap(staging_.Get(), 0);
    for (int i = 0; i < 4; ++i) rgba[i] = half_to_float(h[i]);
    return true;
}

bool Pipeline::read_image(ID3D11Texture2D* src, const std::function<void(int, int, const RowReader&)>& use, std::wstring& error) {
    if (!src) return error = L"null", false;
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    const DXGI_FORMAT format = typed_format(sd.Format);
    const bool half = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (!half && !bgra && format != DXGI_FORMAT_R8G8B8A8_UNORM) return error = L"読めない画像の形式: " + format_name(sd.Format), false;
    if (sd.SampleDesc.Count != 1) return error = L"読めない画像 (マルチサンプル)", false;
    ComPtr<ID3D11Device> device;
    src->GetDevice(&device);
    if (!device) return error = L"デバイスを取れない", false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = sd.Width;
    td.Height = sd.Height;
    td.MipLevels = td.ArraySize = 1;
    td.Format = sd.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    HRESULT hr = device->CreateTexture2D(&td, nullptr, &staging);
    if (FAILED(hr)) return error = hr_text(L"CreateTexture2D(staging)", hr), false;
    ComPtr<ID3D11DeviceContext> ctx;
    device->GetImmediateContext(&ctx);
    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) return error = hr_text(L"Map(staging)", hr), false;
    std::vector<float> table;  // 半精度 → float (画素が多いので先に全部の値を作っておく)
    if (half) {
        table.resize(65536);
        for (std::size_t i = 0; i < table.size(); ++i) table[i] = half_to_float(static_cast<std::uint16_t>(i));
    }
    const std::size_t w = sd.Width;
    use(static_cast<int>(sd.Width), static_cast<int>(sd.Height), [&](int y, float* rgba) {
        const auto* line = static_cast<const std::uint8_t*>(m.pData) + static_cast<std::size_t>(y) * m.RowPitch;
        if (half) {
            const auto* p = reinterpret_cast<const std::uint16_t*>(line);
            for (std::size_t i = 0; i < w * 4; ++i) rgba[i] = table[p[i]];
            return;
        }
        for (std::size_t x = 0; x < w; ++x) {
            const std::uint8_t* p = line + x * 4;
            rgba[x * 4 + 0] = static_cast<float>(p[bgra ? 2 : 0]) / 255.0f;
            rgba[x * 4 + 1] = static_cast<float>(p[1]) / 255.0f;
            rgba[x * 4 + 2] = static_cast<float>(p[bgra ? 0 : 2]) / 255.0f;
            rgba[x * 4 + 3] = static_cast<float>(p[3]) / 255.0f;
        }
    });
    ctx->Unmap(staging.Get(), 0);
    return true;
}

bool Pipeline::read_cells(ID3D11Texture2D* src, const PixelRect& area, int f, Size size, std::vector<std::uint16_t>& half,
                          std::wstring& error) {
    half.clear();
    if (!src) return error = L"null", false;
    if (f < 1 || size.width < 1 || size.height < 1 || size.width > kIrisMaskSize || size.height > kIrisMaskSize)
        return error = L"読む範囲がおかしい", false;
    ComPtr<ID3D11Device> device;
    src->GetDevice(&device);
    if (!device) return error = L"デバイスを取れない", false;
    if (!ensure_device(device.Get(), error) || !ensure_iris(error)) return false;
    if (!iris_reduce_error_.empty()) return error = iris_reduce_error_, false;
    if (!cs_iris_reduce_ && !compile_cs(device_.Get(), shaders::k_iris, "iris.hlsl", "cs_iris_reduce", cs_iris_reduce_, error))
        return iris_reduce_error_ = error, false;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!make_srv(src, srv, L"絞りの形のレイヤー", error)) return false;
    if (!cells_staging_) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = kIrisMaskSize;
        td.MipLevels = td.ArraySize = 1;
        td.Format = kWorkFormat;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &cells_staging_);
        if (FAILED(hr)) return error = hr_text(L"CreateTexture2D(絞りの形の読み取り)", hr), false;
    }
    pool_.begin_frame(0);
    PoolTexture* cells = pool_.acquire(kIrisMaskSize, kIrisMaskSize, kWorkFormat, error);
    if (!cells) return false;
    IrisConstants c{};
    c.fft[0] = f;
    c.area[0] = size.width;
    c.area[1] = size.height;
    c.rect[0] = area.x0;
    c.rect[1] = area.y0;
    c.rect[2] = area.x1;
    c.rect[3] = area.y1;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        run_iris_shader(ctx.Get(), cb_iris_.Get(), lin_border_.Get(), cs_iris_reduce_.Get(), c, srv.Get(), nullptr, cells->uav.Get(),
                        nullptr, dispatch_count(size.width, kGroup), dispatch_count(size.height, kGroup));
    }
    const D3D11_BOX box{0, 0, 0, static_cast<UINT>(size.width), static_cast<UINT>(size.height), 1};
    ctx->CopySubresourceRegion(cells_staging_.Get(), 0, 0, 0, 0, cells->tex.Get(), 0, &box);
    TexturePool::release(cells);
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = ctx->Map(cells_staging_.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) return error = hr_text(L"Map(絞りの形の読み取り)", hr), false;
    const std::size_t line = static_cast<std::size_t>(size.width) * 4;
    half.resize(line * static_cast<std::size_t>(size.height));
    for (std::size_t y = 0; y < static_cast<std::size_t>(size.height); ++y)
        std::memcpy(half.data() + y * line, static_cast<const std::uint8_t*>(m.pData) + y * m.RowPitch, line * sizeof(std::uint16_t));
    ctx->Unmap(cells_staging_.Get(), 0);
    return true;
}

bool Pipeline::draw_iris_form(ID3D11Texture2D* dst, const IrisPlan& form, const IrisShape* shape, std::uint64_t shape_id,
                              const ColorSpace& cs, std::wstring& error) {
    if (!dst) return error = L"書き込み先のテクスチャが null", false;
    ComPtr<ID3D11Device> device;
    dst->GetDevice(&device);
    if (!device) return error = L"デバイスを取れない", false;
    if (!ensure_device(device.Get(), error) || !ensure_iris(error)) return false;
    if (!iris_view_error_.empty()) return error = iris_view_error_, false;
    if (!cs_iris_view_ && !compile_cs(device_.Get(), shaders::k_iris, "iris.hlsl", "cs_iris_view", cs_iris_view_, error))
        return iris_view_error_ = error, false;
    D3D11_TEXTURE2D_DESC dd{};
    dst->GetDesc(&dd);
    const Size canvas{static_cast<int>(dd.Width), static_cast<int>(dd.Height)};
    ComPtr<ID3D11UnorderedAccessView> uav;
    if (!make_dst_uav(dst, canvas, uav, error)) return false;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (form.image && !ensure_iris_shape(ctx.Get(), shape, shape_id, error)) return false;
    IrisConstants c{};
    c.area[0] = canvas.width;
    c.area[1] = canvas.height;
    c.flags[0] = form.image ? 1 : 0;
    set_iris_form(c, form);
    c.ca[0] = static_cast<float>(iris_view_radius(form, canvas));
    c.ca[1] = static_cast<float>(cs.transfer);
    c.ca[2] = static_cast<float>(cs.gamma);
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        ID3D11ShaderResourceView* table = form.image ? shape_srv_ : nullptr;
        ctx->CSSetShaderResources(2, 1, &table);
        run_iris_shader(ctx.Get(), cb_iris_.Get(), lin_border_.Get(), cs_iris_view_.Get(), c, nullptr, nullptr, uav.Get(), nullptr,
                        dispatch_count(canvas.width, kGroup), dispatch_count(canvas.height, kGroup));
        ID3D11ShaderResourceView* none = nullptr;
        ctx->CSSetShaderResources(2, 1, &none);
    }
    return true;
}

}  // namespace deepglow::win
