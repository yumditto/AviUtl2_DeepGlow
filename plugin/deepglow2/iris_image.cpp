#include "iris_image.hpp"

#include <algorithm>
#include <utility>

#include "deepglow/half.hpp"
#include "gpu/pipeline.hpp"
#include "user_files.hpp"

namespace deepglow::win {

namespace {
constexpr std::size_t kKeep = 8;        // 覚えておく数 (画像・形それぞれ。いちばん長く使っていないものから捨てる)
constexpr std::size_t kKeepLayers = 4;  // レイヤーの分 (動いていると毎コマ新しくなるので少なめ)

// 新しい 1 つを入れる場所を空ける
template <class T>
void make_room(std::vector<T>& v, std::size_t keep) {
    if (v.size() < keep) return;
    v.erase(std::min_element(v.begin(), v.end(), [](const T& a, const T& b) { return a.used < b.used; }));
}

// read_cells の半精度 (0〜1) → 画素
void to_cells(const std::vector<std::uint16_t>& half, Size size, IrisCells& out) {
    static const std::vector<float> table = [] {
        std::vector<float> t(65536);
        for (std::size_t i = 0; i < t.size(); ++i) t[i] = half_to_float(static_cast<std::uint16_t>(i));
        return t;
    }();
    out.width = size.width;
    out.height = size.height;
    out.rgba.resize(half.size() / 4);
    for (std::size_t i = 0; i < out.rgba.size(); ++i)
        for (std::size_t k = 0; k < 4; ++k) out.rgba[i][k] = table[half[i * 4 + k]];
}
}  // namespace

IrisImage IrisImageCache::get(const std::wstring& path, IrisMaskSource source, double roundness, const Fetch& fetch, std::wstring& note) {
    ++clock_;
    std::uint64_t time = 0, size = 0;
    file_stamp(path, time, size);
    auto src = std::find_if(sources_.begin(), sources_.end(), [&](const Source& s) {
        return s.path == path && s.time == time && s.size == size && s.source == source;
    });
    if (src == sources_.end()) {
        const auto tex = fetch(path, note);
        if (!tex) return {};
        Source s;
        s.path = path;
        s.time = time;
        s.size = size;
        s.source = source;
        s.id = ++next_id_;
        const auto use = [&](int w, int h, const Pipeline::RowReader& row) {
            s.polar = iris_polar(iris_mask_from_image(w, h, row, source));
        };
        if (!pipeline().read_image(tex.Get(), use, note)) return {};
        std::erase_if(sources_, [&](const Source& o) { return o.path == path && (o.time != time || o.size != size); });  // 前の中身
        make_room(sources_, kKeep);
        sources_.push_back(std::move(s));
        src = sources_.end() - 1;
    }
    src->used = clock_;
    if (src->polar.empty()) return note = path + L" から形を取り出せない (全体が同じ色か、何も描かれていない)", IrisImage{};
    const IrisImage image = shape_of(src->id, src->polar, roundness);
    if (!image.shape) note = path + L" の形が小さすぎる";
    return image;
}

IrisImage IrisImageCache::get_layer(ID3D11Texture2D* tex, Size size, IrisMaskSource source, double roundness, std::wstring& note) {
    ++clock_;
    const PixelRect all{0, 0, size.width, size.height};
    const int f = iris_cell_scale(size.width, size.height);
    std::vector<std::uint16_t> cells;
    if (!pipeline().read_cells(tex, all, f, iris_cell_size(all, f), cells, note)) return {};
    auto src = std::find_if(layers_.begin(), layers_.end(), [&](const Layer& s) {
        return s.size == size && s.source == source && s.cells == cells;
    });
    if (src == layers_.end()) {
        bool failed = false, first = true;
        const auto read = [&](const PixelRect& area, int k, IrisCells& out) {
            const Size n = iris_cell_size(area, k);
            if (std::exchange(first, false)) return to_cells(cells, n, out), true;  // 1 回目は全体 = もう読んである
            std::vector<std::uint16_t> part;
            if (!pipeline().read_cells(tex, area, k, n, part, note)) return failed = true, false;
            return to_cells(part, n, out), true;
        };
        IrisPolar polar = iris_polar(iris_mask(size.width, size.height, read, source, true));
        if (failed) return {};
        make_room(layers_, kKeepLayers);
        layers_.push_back(Layer{size, source, std::move(cells), ++next_id_, 0, std::move(polar)});
        src = layers_.end() - 1;
    }
    src->used = clock_;
    if (src->polar.empty()) return note = L"形を取り出せない (何も描かれていない)", IrisImage{};
    const IrisImage image = shape_of(src->id, src->polar, roundness);
    if (!image.shape) note = L"形が小さすぎる";
    return image;
}

IrisImage IrisImageCache::shape_of(std::uint64_t source, const IrisPolar& polar, double roundness) {
    auto sh = std::find_if(shapes_.begin(), shapes_.end(), [&](const Shape& s) { return s.source == source && s.roundness == roundness; });
    if (sh == shapes_.end()) {
        Shape s;
        s.source = source;
        s.roundness = roundness;
        s.id = ++next_id_;
        s.shape = std::make_shared<const IrisShape>(make_iris_shape(polar, roundness));
        make_room(shapes_, kKeep);
        shapes_.push_back(std::move(s));
        sh = shapes_.end() - 1;
    }
    sh->used = clock_;
    if (sh->shape->empty()) return {};
    return {sh->shape, sh->id};
}

}  // namespace deepglow::win
