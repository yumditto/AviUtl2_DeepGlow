#pragma once
// 作業用テクスチャの置き場。大きさ・形式が同じものを使い回す (毎フレーム作り直さない)。
// 処理の始めに begin_frame(owner) で全部を「空き」に戻し、acquire() で借り、終わりに end_frame() を呼ぶ。
// いつ手放すかは core の pool_policy (S17):
//  - 同じオブジェクトが前に使っていて今回使わなかったもの (スライダーで大きさが変わった) はすぐ手放す
//  - 長く使われていないものは手放す
//  - GPU のメモリが足りなくなりそうなら、使っていないものを古い順に手放す
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <dxgi1_4.h>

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
    std::uint64_t owner = 0;  // 最後に使った処理の持ち主 (deepglow::pool_owner_key)
    bool in_use = false;
};

class TexturePool {
public:
    void reset(ID3D11Device* device);
    // 1 回の処理の始め。owner = どのオブジェクトの処理か (0 = 不明)
    void begin_frame(std::uint64_t owner);
    // 空いているものを返す (同じ持ち主が前に使ったものを優先)。無ければ作る (失敗したら null と error)
    PoolTexture* acquire(int width, int height, DXGI_FORMAT format, std::wstring& error);
    // 使い終わったものを、同じ処理の中で次に借りる人へ回す (S11。GPU は出した順に処理するので安全)
    static void release(PoolTexture* t) {
        if (t) t->in_use = false;
    }
    // 処理の終わり。要らなくなったものを手放す (max_age 回使われていないものも)
    void end_frame(std::uint64_t max_age);
    // 全部手放す (1.8.2)。処理が途中で失敗したとき、GPU のメモリをふさいだままにしない
    void clear() { items_.clear(); }
    std::size_t bytes() const;
    std::size_t count() const { return items_.size(); }
    // 作れなかったので、使っていないものを手放して作り直した回数 (診断用)
    std::uint64_t retries() const { return retries_; }

private:
    // 今回の処理で使っていないもののうち、pred に当てはまるものを手放す
    template <class Pred>
    void drop_unused(Pred pred);

    ComPtr<ID3D11Device> device_;
    ComPtr<IDXGIAdapter3> adapter_;  // GPU のメモリの量を聞く (Windows 10 以降。無ければ null)
    std::vector<std::unique_ptr<PoolTexture>> items_;
    std::uint64_t frame_ = 0;
    std::uint64_t owner_ = 0;
    std::uint64_t retries_ = 0;
};

}  // namespace deepglow::win
