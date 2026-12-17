#pragma once
// 作業用テクスチャの置き場。大きさ・形式が同じものを使い回す (毎フレーム作り直さない)。
// フレームの始めに begin_frame() で全部を「空き」に戻し、acquire() で借りる。
// 長く使われていないものは trim() で手放す (オブジェクトの大きさが変わり続けても溜まらない)
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "d3d_common.hpp"

namespace deepglow::win {

struct PoolTexture {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    int width = 0;
    int height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::uint64_t last_used = 0;
    bool in_use = false;
};

class TexturePool {
public:
    void reset(ID3D11Device* device);
    void begin_frame();
    // 空いているものを返す。無ければ作る (失敗したら null と error)
    PoolTexture* acquire(int width, int height, DXGI_FORMAT format, std::wstring& error);
    // 使い終わったものを、同じフレームの中で次に借りる人へ回す (S11。GPU は出した順に処理するので安全)
    static void release(PoolTexture* t) {
        if (t) t->in_use = false;
    }
    // max_age フレーム使われていないものを手放す
    void trim(std::uint64_t max_age);
    std::size_t bytes() const;
    std::size_t count() const { return items_.size(); }

private:
    ComPtr<ID3D11Device> device_;
    std::vector<std::unique_ptr<PoolTexture>> items_;
    std::uint64_t frame_ = 0;
};

}  // namespace deepglow::win
