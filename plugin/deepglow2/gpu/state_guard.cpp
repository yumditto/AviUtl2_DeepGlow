#include "state_guard.hpp"

namespace deepglow::win {

ComPtr<ID3DDeviceContextState> create_own_state(ID3D11Device* device) {
    ComPtr<ID3DDeviceContextState> state;
    ComPtr<ID3D11Device1> device1;
    if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&device1)))) return state;
    const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
    const UINT flags = (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
                           ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED
                           : 0;
    device1->CreateDeviceContextState(flags, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &state);
    return state;
}

StateGuard::StateGuard(ID3D11DeviceContext* ctx, ID3DDeviceContextState* own) : ctx_(ctx) {
    if (own && SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1_)))) {
        mode_ = GuardMode::Swap;
        ctx1_->SwapDeviceContextState(own, &host_state_);
        return;
    }
    mode_ = GuardMode::Manual;
    ctx->CSGetShader(&cs_, nullptr, nullptr);
    ctx->CSGetShaderResources(0, kSrvSlots, srv_);
    ctx->CSGetUnorderedAccessViews(0, kUavSlots, uav_);
    ctx->CSGetConstantBuffers(0, 1, &cb0_);
    ctx->CSGetSamplers(0, 2, samplers_);
}

StateGuard::~StateGuard() {
    if (mode_ == GuardMode::Swap) {
        ctx_->ClearState();  // 自前の状態に本体のリソースを残さない (今の=自前の状態だけを消す)
        ctx1_->SwapDeviceContextState(host_state_.Get(), nullptr);
        return;
    }
    ctx_->CSSetShader(cs_.Get(), nullptr, 0);
    ctx_->CSSetShaderResources(0, kSrvSlots, srv_);
    const UINT keep_counts[kUavSlots] = {static_cast<UINT>(-1), static_cast<UINT>(-1)};
    ctx_->CSSetUnorderedAccessViews(0, kUavSlots, uav_, keep_counts);
    ID3D11Buffer* cb = cb0_.Get();
    ctx_->CSSetConstantBuffers(0, 1, &cb);
    ctx_->CSSetSamplers(0, 2, samplers_);
    for (auto* v : srv_)
        if (v) v->Release();
    for (auto* v : uav_)
        if (v) v->Release();
    for (auto* v : samplers_)
        if (v) v->Release();
}

}  // namespace deepglow::win
