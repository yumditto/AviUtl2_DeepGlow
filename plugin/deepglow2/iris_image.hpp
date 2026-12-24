#pragma once
// 画像の形の絞り: 画像ファイル (1.8.0) や別のレイヤー (1.9.0) から作った形を覚えておく。
//   画像ファイル : 画像を読むのは、選んだとき・ファイルが変わったときだけ
//   別のレイヤー : 動いているかもしれないので、毎回 GPU で縮めたものを CPU に読み、前と同じ中身なら作り直さない
// 計算は core の iris_shape。GPU から CPU に読む所だけ Pipeline::read_image / read_cells を使う
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "deepglow/iris_shape.hpp"

namespace deepglow::win {

struct IrisImage {
    std::shared_ptr<const IrisShape> shape;  // null なら使えない
    std::uint64_t id = 0;                    // 中身ごとの番号 (GPU に送り直すかの目印)
};

class IrisImageCache {
public:
    // 本体に画像ファイルを読ませて、本体の画像を返す。読めなければ null と note
    using Fetch = std::function<Microsoft::WRL::ComPtr<ID3D11Texture2D>(const std::wstring& path, std::wstring& note)>;
    // path の画像の形 (丸み 0〜1)。使えなければ shape = null で note に理由
    IrisImage get(const std::wstring& path, IrisMaskSource source, double roundness, const Fetch& fetch, std::wstring& note);
    // 別のレイヤーの画像 tex の形 (1.9.0)
    IrisImage get_layer(ID3D11Texture2D* tex, Size size, IrisMaskSource source, double roundness, std::wstring& note);

private:
    struct Source {
        std::wstring path;
        std::uint64_t time = 0, size = 0;  // ファイルの更新日時と大きさ
        IrisMaskSource source = IrisMaskSource::Auto;
        std::uint64_t id = 0, used = 0;
        IrisPolar polar;                   // 形が見つからなければ empty
    };
    struct Layer {
        Size size;
        IrisMaskSource source = IrisMaskSource::Auto;
        std::vector<std::uint16_t> cells;  // 全体を縮めたもの (Pipeline::read_cells)。これが同じなら同じ形とみなす
        std::uint64_t id = 0, used = 0;
        IrisPolar polar;
    };
    struct Shape {
        std::uint64_t source = 0, id = 0, used = 0;
        double roundness = 0.0;
        std::shared_ptr<const IrisShape> shape;
    };
    // 極座標の形 (番号 source) に丸みを付けた表
    IrisImage shape_of(std::uint64_t source, const IrisPolar& polar, double roundness);

    std::vector<Source> sources_;
    std::vector<Layer> layers_;
    std::vector<Shape> shapes_;
    std::uint64_t clock_ = 0, next_id_ = 0;
};

}  // namespace deepglow::win
