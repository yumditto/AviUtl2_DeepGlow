#include "iris_image.hpp"

#include <algorithm>
#include <utility>

#include "gpu/pipeline.hpp"
#include "user_files.hpp"

namespace deepglow::win {

namespace {
constexpr std::size_t kKeep = 8;  // 覚えておく数 (画像・形それぞれ。いちばん長く使っていないものから捨てる)

// 新しい 1 つを入れる場所を空ける
template <class T>
void make_room(std::vector<T>& v) {
    if (v.size() < kKeep) return;
    v.erase(std::min_element(v.begin(), v.end(), [](const T& a, const T& b) { return a.used < b.used; }));
}
}  // namespace

IrisImage IrisImageCache::get(const std::wstring& path, double roundness, const Fetch& fetch, std::wstring& note) {
    ++clock_;
    std::uint64_t time = 0, size = 0;
    file_stamp(path, time, size);
    auto src = std::find_if(sources_.begin(), sources_.end(),
                            [&](const Source& s) { return s.path == path && s.time == time && s.size == size; });
    if (src == sources_.end()) {
        const auto tex = fetch(path, note);
        if (!tex) return {};
        Source s;
        s.path = path;
        s.time = time;
        s.size = size;
        s.id = ++next_id_;
        const auto use = [&](int w, int h, const Pipeline::RowReader& row) { s.polar = iris_polar(iris_mask_from_image(w, h, row)); };
        if (!pipeline().read_image(tex.Get(), use, note)) return {};
        std::erase_if(sources_, [&](const Source& o) { return o.path == path; });  // 前の中身
        make_room(sources_);
        sources_.push_back(std::move(s));
        src = sources_.end() - 1;
    }
    src->used = clock_;
    if (src->polar.empty()) return note = path + L" から形を取り出せない (全体が同じ色か、何も描かれていない)", IrisImage{};

    auto sh = std::find_if(shapes_.begin(), shapes_.end(),
                           [&](const Shape& s) { return s.source == src->id && s.roundness == roundness; });
    if (sh == shapes_.end()) {
        Shape s;
        s.source = src->id;
        s.roundness = roundness;
        s.id = ++next_id_;
        s.shape = std::make_shared<const IrisShape>(make_iris_shape(src->polar, roundness));
        make_room(shapes_);
        shapes_.push_back(std::move(s));
        sh = shapes_.end() - 1;
    }
    sh->used = clock_;
    if (sh->shape->empty()) return note = path + L" の形が小さすぎる", IrisImage{};
    return {sh->shape, sh->id};
}

}  // namespace deepglow::win
