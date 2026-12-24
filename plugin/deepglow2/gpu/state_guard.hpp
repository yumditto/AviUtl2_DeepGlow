#pragma once
// 本体のデバイスコンテキストの状態を、自前の処理の前後で退避・復元する (RAII)。
//   - Swap   : ID3D11DeviceContext1::SwapDeviceContextState で丸ごと入れ替える (既定)
//   - Manual : コンピュートシェーダのスロット (このプラグインが触る所) だけを退避して戻す (Swap が使えない環境の予備)
// 自前の処理はコンピュートシェーダだけを使う。描画パイプラインを使うようにしたら Manual の退避対象も足すこと
#include "d3d_common.hpp"

namespace deepglow::win {

enum class GuardMode { Swap, Manual };

// Swap 用の自前の状態を作る (作れなければ null を返す → Manual になる)
ComPtr<ID3DDeviceContextState> create_own_state(ID3D11Device* device);

class StateGuard {
public:
    // own が null なら Manual
    StateGuard(ID3D11DeviceContext* ctx, ID3DDeviceContextState* own);
    ~StateGuard();
    StateGuard(const StateGuard&) = delete;
    StateGuard& operator=(const StateGuard&) = delete;

    GuardMode mode() const { return mode_; }

    static constexpr UINT kSrvSlots = 14;  // t0〜t13 (Pipeline が使う数。足りないと本体の画像が外れたままになる。1.8.2)
    static constexpr UINT kUavSlots = 2;

private:
    ID3D11DeviceContext* ctx_;
    GuardMode mode_ = GuardMode::Manual;
    // Swap
    ComPtr<ID3D11DeviceContext1> ctx1_;
    ComPtr<ID3DDeviceContextState> host_state_;
    // Manual
    ComPtr<ID3D11ComputeShader> cs_;
    ID3D11ShaderResourceView* srv_[kSrvSlots] = {};
    ID3D11UnorderedAccessView* uav_[kUavSlots] = {};
    ComPtr<ID3D11Buffer> cb0_;
    ID3D11SamplerState* samplers_[2] = {};
};

}  // namespace deepglow::win
