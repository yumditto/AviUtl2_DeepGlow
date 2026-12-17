#include "pipeline.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "deepglow/half.hpp"
#include "deepglow/plan.hpp"
#include "deepglow_shaders.hpp"

namespace deepglow::win {
namespace {

constexpr int kGroup = 8;                // シェーダの numthreads(8, 8, 1)
constexpr std::uint64_t kTrimAge = 300;  // これだけのフレーム使われない作業用テクスチャは手放す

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
};
static_assert(sizeof(GlowConstants) == 256);

bool compile_cs(ID3D11Device* device, const char* entry, ComPtr<ID3D11ComputeShader>& out, std::wstring& error) {
    ComPtr<ID3DBlob> blob, errors;
    const HRESULT hr = D3DCompile(shaders::k_glow, std::strlen(shaders::k_glow), "glow.hlsl", nullptr, nullptr, entry,
                                  "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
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

void set_size(int out[2], int w, int h) {
    out[0] = w;
    out[1] = h;
}

void set_size(int out[2], const PoolTexture* t) { set_size(out, t->width, t->height); }

void set4(float out[4], const float in[4]) { std::copy(in, in + 4, out); }

// 層の変換を定数に入れる。m は cs_warp なら B、合成なら A
void set_layer(float m[4], float c[4], float sz[4], const Warp& w, const float mat[4], Size canvas) {
    set4(m, mat);
    c[0] = static_cast<float>(canvas.width) * 0.5f;
    c[1] = static_cast<float>(canvas.height) * 0.5f;
    c[2] = w.origin[0];
    c[3] = w.origin[1];
    sz[0] = 1.0f / static_cast<float>(std::max(w.work.width, 1));  // 層が無いとき (大きさ 0) も割らない
    sz[1] = 1.0f / static_cast<float>(std::max(w.work.height, 1));
    sz[2] = 1.0f / static_cast<float>(canvas.width);
    sz[3] = 1.0f / static_cast<float>(canvas.height);
}

}  // namespace

struct Pipeline::Pass {
    ID3D11ComputeShader* cs = nullptr;
    ID3D11ShaderResourceView* srv[6] = {};
    ID3D11UnorderedAccessView* uav[2] = {};
    GlowConstants c{};
    int width = 0, height = 0;  // 実行する大きさ (書く側)
};

Pipeline& pipeline() {
    static Pipeline instance;
    return instance;
}

bool Pipeline::ensure_device(ID3D11Device* device, std::wstring& error) {
    if (device_.Get() == device && cs_prefilter_ && cs_down_ && cs_warp_ && cs_blur_ && cs_upcombine_ && cs_composite_)
        return true;
    *this = Pipeline{};
    device_ = device;
    if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return error = L"D3D11 の機能レベル 11_0 未満 (未対応)", false;
    if (!compile_cs(device, "cs_prefilter", cs_prefilter_, error)) return false;
    if (!compile_cs(device, "cs_down", cs_down_, error)) return false;
    if (!compile_cs(device, "cs_warp", cs_warp_, error)) return false;
    if (!compile_cs(device, "cs_blur", cs_blur_, error)) return false;
    if (!compile_cs(device, "cs_upcombine", cs_upcombine_, error)) return false;
    if (!compile_cs(device, "cs_composite", cs_composite_, error)) return false;

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(GlowConstants);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    HRESULT hr = device->CreateBuffer(&bd, nullptr, &cb_);
    if (FAILED(hr)) return error = hr_text(L"CreateBuffer(定数)", hr), false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;  // BorderColor は {0,0,0,0} (透明)
    hr = device->CreateSamplerState(&sd, &lin_border_);
    if (FAILED(hr)) return error = hr_text(L"CreateSamplerState(線形)", hr), false;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    hr = device->CreateSamplerState(&sd, &point_border_);
    if (FAILED(hr)) return error = hr_text(L"CreateSamplerState(補間なし)", hr), false;

    own_state_ = create_own_state(device);
    pool_.reset(device);
    timer_.reset(device);
    return true;
}

void Pipeline::dispatch(ID3D11DeviceContext* ctx, const Pass& pass) {
    ctx->UpdateSubresource(cb_.Get(), 0, nullptr, &pass.c, 0, 0);
    ctx->CSSetShader(pass.cs, nullptr, 0);
    ID3D11Buffer* cb = cb_.Get();
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* s[2] = {lin_border_.Get(), point_border_.Get()};
    ctx->CSSetSamplers(0, 2, s);
    ctx->CSSetShaderResources(0, 6, pass.srv);
    ctx->CSSetUnorderedAccessViews(0, 2, pass.uav, nullptr);
    ctx->Dispatch(static_cast<UINT>(dispatch_count(pass.width, kGroup)), static_cast<UINT>(dispatch_count(pass.height, kGroup)),
                  1);
    // 次のパスで読む側・書く側が入れ替わるので、毎回外す
    ID3D11ShaderResourceView* no_srv[6] = {};
    ID3D11UnorderedAccessView* no_uav[2] = {};
    ctx->CSSetShaderResources(0, 6, no_srv);
    ctx->CSSetUnorderedAccessViews(0, 2, no_uav, nullptr);
}

PoolTexture* Pipeline::run_layer(ID3D11DeviceContext* ctx, const GlowLayer& layer, PoolTexture* canvas0, Size canvas,
                                const QualityParams& q, float extra_threshold, float threshold_soft, bool gamma_off,
                                const ChromaticShift& ca, PoolTexture** wide, std::wstring& error) {
    const int n = static_cast<int>(layer.weights_rgb.size());
    if (n == 0) return nullptr;
    const int start = std::clamp(layer.start_level, 0, n - 1);
    std::vector<PoolTexture*> lv, tmp;  // lv: 段 (縮小 → ぼかした結果), tmp: 横ぼかし → 足し上げた結果
    for (const auto& s : pyramid_sizes(layer.warp.work, n)) {
        PoolTexture* a = pool_.acquire(s.width, s.height, kWorkFormat, error);
        PoolTexture* b = a ? pool_.acquire(s.width, s.height, kWorkFormat, error) : nullptr;
        if (!a || !b) return nullptr;
        lv.push_back(a);
        tmp.push_back(b);
    }

    // キャンバスの段 0 → 作業空間 (変換なしなら余白を付けて写すだけ)
    {
        Pass p;
        p.cs = cs_warp_.Get();
        p.srv[0] = canvas0->srv.Get();
        p.uav[0] = lv[0]->uav.Get();
        set_size(p.c.dst_size, lv[0]);
        p.c.taps = layer.warp.taps;
        p.c.p1[0] = layer.warp.step[0];
        p.c.p1[1] = layer.warp.step[1];
        set_layer(p.c.l0_m, p.c.l0_c, p.c.l0_s, layer.warp, layer.warp.b, canvas);
        if (extra_threshold > 0.0f) {
            // しきい値は sRGB の明るさで指定 → キャンバスの段 0 (リニア) で比べるので直す (ガンマ補正オフならそのまま)
            const double t = extra_threshold;
            p.c.flags |= 16;
            p.c.p0[0] = gamma_off ? extra_threshold
                                  : static_cast<float>(t <= 0.04045 ? t / 12.92 : std::pow((t + 0.055) / 1.055, 2.4));
            p.c.p0[1] = threshold_soft;
        }
        p.width = lv[0]->width;
        p.height = lv[0]->height;
        dispatch(ctx, p);
    }

    // 縮小 (2^(段数-1) の倍数に揃えてあるので端数なし)
    const int down_flags = q.down13 ? 2 : 0;
    for (int i = 1; i < n; ++i) {
        PoolTexture* from = lv[static_cast<size_t>(i - 1)];
        PoolTexture* to = lv[static_cast<size_t>(i)];
        Pass p;
        p.cs = cs_down_.Get();
        p.srv[0] = from->srv.Get();
        p.uav[0] = to->uav.Get();
        set_size(p.c.src_size, from);
        set_size(p.c.dst_size, to);
        p.c.flags = down_flags;
        p.width = to->width;
        p.height = to->height;
        dispatch(ctx, p);
    }

    // 各段のガウス (横: lv → tmp、縦: tmp → lv)。ダウンサンプリングで使わない段は飛ばす
    for (int i = start; i < n; ++i) {
        PoolTexture* a = lv[static_cast<size_t>(i)];
        PoolTexture* b = tmp[static_cast<size_t>(i)];
        Pass p;
        p.cs = cs_blur_.Get();
        set_size(p.c.src_size, a);
        set_size(p.c.dst_size, a);
        p.c.taps = q.taps;
        p.c.p1[2] = static_cast<float>(q.blur_sigma);
        p.width = a->width;
        p.height = a->height;
        p.srv[0] = a->srv.Get();
        p.uav[0] = b->uav.Get();
        p.c.p1[0] = 1.0f;
        p.c.p1[1] = 0.0f;
        dispatch(ctx, p);
        p.srv[0] = b->srv.Get();
        p.uav[0] = a->uav.Get();
        p.c.p1[0] = 0.0f;
        p.c.p1[1] = 1.0f;
        dispatch(ctx, p);
    }

    // 小さい段から足し上げる (結果は tmp[i]。tmp[start] がこの層のグロー)
    for (int i = n - 1; i >= start; --i) {
        PoolTexture* a = lv[static_cast<size_t>(i)];
        Pass p;
        p.cs = cs_upcombine_.Get();
        p.srv[0] = a->srv.Get();
        p.c.flags = q.up_tent ? 2 : 0;
        if (i < n - 1) {
            PoolTexture* smaller = tmp[static_cast<size_t>(i + 1)];
            p.srv[1] = smaller->srv.Get();
            set_size(p.c.src_size, smaller);
            p.c.flags |= 1;
        }
        p.uav[0] = tmp[static_cast<size_t>(i)]->uav.Get();
        set_size(p.c.dst_size, a);
        const float pos = i < static_cast<int>(layer.level_pos.size()) ? layer.level_pos[static_cast<size_t>(i)] : 1.0f;
        if (ca.enabled && pos > 0.0f) {
            // この段のずれ = 全体のずれ × 段の位置 (芯 0 → 外側 1)
            p.c.flags |= 4 | (ca.parallel ? 8 : 0);
            set_layer(p.c.l0_m, p.c.l0_c, p.c.l0_s, layer.warp, layer.warp.a, canvas);
            if (ca.parallel) {
                // キャンバスの px → 作業空間の px (A) → uv
                const float* m = layer.warp.a;
                p.c.p1[0] = pos * (m[0] * ca.dx + m[1] * ca.dy) / static_cast<float>(layer.warp.work.width);
                p.c.p1[1] = pos * (m[2] * ca.dx + m[3] * ca.dy) / static_cast<float>(layer.warp.work.height);
            } else {
                p.c.p1[2] = pos * ca.radial;  // 放射状は作業空間でも同じ率 (A は線形)
            }
        }
        for (int c = 0; c < 3; ++c) p.c.p0[c] = layer.weights_rgb[static_cast<size_t>(i)][static_cast<size_t>(c)];
        p.width = a->width;
        p.height = a->height;
        dispatch(ctx, p);
    }
    // 広い光 (レンズダート用): 外側の 3 段ぶんだけを足し上げた途中の結果
    if (wide) *wide = tmp[static_cast<size_t>(std::max(start, n - 3))];
    return tmp[static_cast<size_t>(start)];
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

bool Pipeline::prepare(ID3D11Texture2D* src, const GlowPassParams& params, std::wstring& error) {
    prepared_ = false;
    base_ = glow_ = streak_ = input_ = wide_ = nullptr;
    if (!src) return error = L"元画像のテクスチャが null", false;
    ComPtr<ID3D11Device> device;
    src->GetDevice(&device);
    if (!ensure_device(device.Get(), error)) return false;

    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    if (sd.SampleDesc.Count != 1) return error = L"元画像がマルチサンプル (未対応)", false;
    if (!(sd.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return error = L"元画像をシェーダで読めない (SRV 不可)", false;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.Format = typed_format(sd.Format);
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> src_srv;
    HRESULT hr = device_->CreateShaderResourceView(src, &vd, &src_srv);
    if (FAILED(hr)) return error = hr_text(L"CreateShaderResourceView(元画像)", hr), false;

    const GlowPlan& plan = params.plan;
    const int sw = static_cast<int>(sd.Width), sh = static_cast<int>(sd.Height);
    const Size canvas = plan.canvas;
    if (canvas.width != sw + 2 * plan.margin || canvas.height != sh + 2 * plan.margin)
        return error = L"計画の大きさと元画像の大きさが合わない", false;
    const bool any_layer = !plan.main.empty() || !plan.streak.empty();
    warp_ = plan.main.warp;
    streak_warp_ = plan.streak.warp;

    // 入力マスク (本体の画像リソース) を読むビュー
    ComPtr<ID3D11ShaderResourceView> mask_srv;
    if (params.mask) {
        D3D11_TEXTURE2D_DESC md{};
        params.mask->GetDesc(&md);
        if (md.SampleDesc.Count != 1 || !(md.BindFlags & D3D11_BIND_SHADER_RESOURCE))
            return error = L"入力マスクの画像をシェーダで読めない", false;
        D3D11_SHADER_RESOURCE_VIEW_DESC mvd{};
        mvd.Format = typed_format(md.Format);
        mvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        mvd.Texture2D.MipLevels = 1;
        hr = device_->CreateShaderResourceView(params.mask, &mvd, &mask_srv);
        if (FAILED(hr)) return error = hr_text(L"CreateShaderResourceView(入力マスク)", hr), false;
    }

    ComPtr<ID3D11ShaderResourceView> ibg_srv;
    if (params.ibg_mode != 0 && params.ibg && !make_srv(params.ibg, ibg_srv, L"画像ベースグロー", error)) return false;

    pool_.begin_frame();
    base_ = pool_.acquire(canvas.width, canvas.height, kWorkFormat, error);
    if (!base_) return false;
    PoolTexture* canvas0 = any_layer ? pool_.acquire(canvas.width, canvas.height, kWorkFormat, error) : nullptr;
    if (any_layer && !canvas0) return false;
    input_ = canvas0;

    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (params.measure) timer_.begin_frame(ctx.Get());
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        guard_mode_ = guard.mode();

        // 前処理: base とキャンバスの段 0
        Pass pre;
        pre.cs = cs_prefilter_.Get();
        pre.srv[0] = src_srv.Get();
        pre.uav[0] = base_->uav.Get();
        pre.uav[1] = canvas0 ? canvas0->uav.Get() : nullptr;
        set_size(pre.c.src_size, sw, sh);
        set_size(pre.c.dst_size, canvas.width, canvas.height);
        pre.c.offset[0] = pre.c.offset[1] = plan.margin;
        pre.c.p0[0] = params.threshold;
        pre.c.p0[1] = params.threshold_soft;
        pre.c.p0[2] = params.saturation_bias;
        pre.c.flags = (std::clamp(params.threshold_mode, 0, 2) << 9) | (params.gamma_off ? 32 : 0);
        if (mask_srv) {
            pre.srv[1] = mask_srv.Get();
            pre.c.flags |= 64 | (params.mask_luma ? 128 : 0) | (params.mask_invert ? 256 : 0);
            set4(pre.c.l1_m, params.mask_map.m);
            set4(pre.c.l1_c, params.mask_map.c);
            set4(pre.c.l1_s, params.mask_map.s);
        }
        if (ibg_srv) {
            pre.srv[2] = ibg_srv.Get();
            pre.c.flags |= std::clamp(params.ibg_mode, 0, 3) << 12;
            set4(pre.c.l0_m, params.ibg_map.m);
            set4(pre.c.l0_c, params.ibg_map.c);
            set4(pre.c.l0_s, params.ibg_map.s);
        }
        pre.width = canvas.width;
        pre.height = canvas.height;
        dispatch(ctx.Get(), pre);
        timer_.mark(ctx.Get(), L"前処理");

        if (!plan.main.empty()) {
            glow_ = run_layer(ctx.Get(), plan.main, canvas0, canvas, plan.quality, 0.0f, 0.0f, params.gamma_off, params.ca, &wide_, error);
            if (!glow_) return false;
            timer_.mark(ctx.Get(), L"グロー");
        }
        if (!plan.streak.empty()) {
            streak_ = run_layer(ctx.Get(), plan.streak, canvas0, canvas, plan.quality, params.streak_threshold,
                                params.threshold_soft, params.gamma_off, params.ca, nullptr, error);
            if (!streak_) return false;
            timer_.mark(ctx.Get(), L"筋");
        }
    }
    prepared_ = true;
    return true;
}

bool Pipeline::present(ID3D11Texture2D* dst, const CompositeParams& params, std::wstring& error) {
    if (!prepared_ || !base_) return error = L"prepare が済んでいない", false;
    prepared_ = false;
    if (!dst) return error = L"書き込み先のテクスチャが null", false;
    ComPtr<ID3D11Device> device;
    dst->GetDevice(&device);
    if (device.Get() != device_.Get()) return error = L"元画像と書き込み先のデバイスが違う", false;

    D3D11_TEXTURE2D_DESC dd{};
    dst->GetDesc(&dd);
    if (static_cast<int>(dd.Width) != base_->width || static_cast<int>(dd.Height) != base_->height)
        return error = L"書き込み先の大きさが余白付きの大きさと違う", false;
    if (!(dd.BindFlags & D3D11_BIND_UNORDERED_ACCESS)) return error = L"書き込み先に UAV を作れない (bind に UAV が無い)", false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = typed_format(dd.Format);
    ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11UnorderedAccessView> dst_uav;
    HRESULT hr = device_->CreateUnorderedAccessView(dst, &ud, &dst_uav);
    if (FAILED(hr)) return error = hr_text(L"CreateUnorderedAccessView(書き込み先)", hr), false;

    ComPtr<ID3D11ShaderResourceView> dirt_srv;
    if (params.dirt_mode == 2 && params.dirt && !make_srv(params.dirt, dirt_srv, L"レンズダート", error)) return false;

    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    {
        StateGuard guard(ctx.Get(), own_state_.Get());
        guard_mode_ = guard.mode();
        const Size canvas{base_->width, base_->height};
        Pass p;
        p.cs = cs_composite_.Get();
        p.srv[0] = base_->srv.Get();
        p.srv[1] = glow_ ? glow_->srv.Get() : nullptr;  // 光なしなら null (読むと 0)
        p.uav[0] = dst_uav.Get();
        set_size(p.c.src_size, base_);
        set_size(p.c.dst_size, base_);
        p.c.flags = (params.glow_only ? 1 : 0) | (params.blocky ? 4 : 0) | (streak_ ? 8 : 0) | (params.gamma_off ? 32 : 0) |
                    (std::clamp(params.tint_mode, 0, 2) << 11);
        set4(p.c.tint, params.tint);
        p.c.flags |= (std::clamp(params.blend, 0, 2) << 15) | (params.view_input ? (1 << 17) : 0) |
                     (params.unmult ? 0 : (1 << 18)) | (std::clamp(params.tonemap, 0, 3) << 19) |
                     (params.dither ? (1 << 21) : 0);
        p.c.p0[0] = std::clamp(params.source_opacity, 0.0f, 1.0f);
        const bool dirt_on = wide_ && (params.dirt_mode == 1 || (params.dirt_mode == 2 && dirt_srv));
        if (dirt_on) {
            p.c.flags |= (1 << 22) | (params.dirt_mode == 1 ? (1 << 23) : 0);
            p.srv[4] = dirt_srv.Get();
            p.srv[5] = wide_->srv.Get();
            set4(p.c.dirt_m, params.dirt_map.m);
            set4(p.c.dirt_c, params.dirt_map.c);
            set4(p.c.dirt_s, params.dirt_map.s);
            if (params.dirt_mode == 1) {
                // 自動生成はキャンバス中心からの位置で作る
                p.c.dirt_c[0] = static_cast<float>(canvas.width) * 0.5f;
                p.c.dirt_c[1] = static_cast<float>(canvas.height) * 0.5f;
            }
            p.c.dirt_p[0] = params.dirt_strength;
            p.c.dirt_p[1] = params.dirt_seed;
            p.c.dirt_p[2] = params.dirt_size;
        }
        p.c.p0[2] = params.gain;
        set_layer(p.c.l0_m, p.c.l0_c, p.c.l0_s, warp_, warp_.a, canvas);
        if (streak_) {
            set_layer(p.c.l1_m, p.c.l1_c, p.c.l1_s, streak_warp_, streak_warp_.a, canvas);
            for (int i = 0; i < 3; ++i) p.c.streak_color[i] = params.streak_color[i];
        }
        p.width = base_->width;
        p.height = base_->height;
        p.srv[2] = streak_ ? streak_->srv.Get() : nullptr;
        p.srv[3] = (params.view_input && input_) ? input_->srv.Get() : nullptr;
        dispatch(ctx.Get(), p);
        timer_.mark(ctx.Get(), L"書き込み");
    }
    timer_.end_frame(ctx.Get());
    base_ = glow_ = streak_ = input_ = wide_ = nullptr;
    pool_.trim(kTrimAge);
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

}  // namespace deepglow::win
