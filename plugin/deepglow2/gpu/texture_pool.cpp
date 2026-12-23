#include "texture_pool.hpp"

#include <algorithm>

#include "deepglow/pool_policy.hpp"

namespace deepglow::win {

namespace {
// GPU のメモリの情報が無いとき、使っていないものを取っておいてよい量
constexpr std::size_t kIdleFallback = std::size_t{1} << 30;  // 1 GiB

std::size_t texture_bytes(const PoolTexture& t) {
    const std::size_t pixel = t.format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16u : 8u;  // 絞りの FFT は 1 画素 16 バイト (1.8.2)
    return static_cast<std::size_t>(t.width) * static_cast<std::size_t>(t.height) * pixel;
}
}  // namespace

void TexturePool::reset(ID3D11Device* device) {
    items_.clear();
    adapter_.Reset();
    device_ = device;
    frame_ = 0;
    owner_ = 0;
    if (!device) return;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && dxgi && SUCCEEDED(dxgi->GetAdapter(&adapter)) && adapter)
        adapter.As(&adapter_);  // 失敗したら null のまま (決まった量で手放す)
}

void TexturePool::begin_frame(std::uint64_t owner) {
    ++frame_;
    owner_ = owner;
    for (auto& t : items_) t->in_use = false;
}

template <class Pred>
void TexturePool::drop_unused(Pred pred) {
    std::erase_if(items_, [&](const std::unique_ptr<PoolTexture>& t) { return !t->in_use && t->last_used != frame_ && pred(*t); });
}

PoolTexture* TexturePool::acquire(int width, int height, DXGI_FORMAT format, std::wstring& error) {
    if (!device_) return error = L"テクスチャ置き場にデバイスが無い", nullptr;
    if (width <= 0 || height <= 0) return error = L"テクスチャの大きさが 0", nullptr;
    // 同じ持ち主が前に使ったもの → ほかの空いているもの の順に探す
    for (int pass = 0; pass < 2; ++pass) {
        for (auto& t : items_) {
            if (!t->in_use && t->width == width && t->height == height && t->format == format &&
                (pass == 1 || t->owner == owner_)) {
                t->in_use = true;
                t->last_used = frame_;
                t->owner = owner_;
                return t.get();
            }
        }
    }
    // 作る前に、このオブジェクトが前に使っていて今回まだ使っていないもの (大きさが変わった) を手放す。
    // スライダーを動かしたとき、古い大きさと新しい大きさの 2 組が同時に GPU のメモリに載らないように
    drop_unused([&](const PoolTexture& t) {
        return pool_stale_for_owner(PoolEntry{texture_bytes(t), t.owner, t.last_used}, frame_, owner_);
    });

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    auto t = std::make_unique<PoolTexture>();
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &t->tex);
    if (FAILED(hr) && hr != DXGI_ERROR_DEVICE_REMOVED) {
        // GPU のメモリが足りない: 今回使っていないものを全部手放して、もう 1 回だけ作る
        const std::size_t before = items_.size();
        drop_unused([](const PoolTexture&) { return true; });
        if (items_.size() != before) {
            ++retries_;
            hr = device_->CreateTexture2D(&td, nullptr, &t->tex);
        }
    }
    if (FAILED(hr)) return error = hr_text(L"CreateTexture2D(作業用)", hr), nullptr;
    hr = device_->CreateShaderResourceView(t->tex.Get(), nullptr, &t->srv);
    if (FAILED(hr)) return error = hr_text(L"CreateShaderResourceView(作業用)", hr), nullptr;
    hr = device_->CreateUnorderedAccessView(t->tex.Get(), nullptr, &t->uav);
    if (FAILED(hr)) return error = hr_text(L"CreateUnorderedAccessView(作業用)", hr), nullptr;
    t->width = width;
    t->height = height;
    t->format = format;
    t->in_use = true;
    t->last_used = frame_;
    t->owner = owner_;
    items_.push_back(std::move(t));
    return items_.back().get();
}

void TexturePool::end_frame(std::uint64_t max_age) {
    std::vector<PoolEntry> entries;
    entries.reserve(items_.size());
    std::size_t idle_bytes = 0;
    for (const auto& t : items_) {
        entries.push_back(PoolEntry{texture_bytes(*t), t->owner, t->last_used});
        if (t->last_used != frame_) idle_bytes += entries.back().bytes;
    }
    std::uint64_t budget = 0, usage = 0;
    if (adapter_ && idle_bytes > 0) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            budget = info.Budget;
            usage = info.CurrentUsage;
        }
    }
    const std::size_t limit = pool_idle_limit(budget, usage, idle_bytes, kIdleFallback);
    const std::vector<std::size_t> drop = pool_evictions(entries, frame_, owner_, max_age, limit);
    // 後ろから消す (番号がずれないように)
    for (auto it = drop.rbegin(); it != drop.rend(); ++it) items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(*it));
}

std::size_t TexturePool::bytes() const {
    std::size_t sum = 0;
    for (const auto& t : items_) sum += texture_bytes(*t);
    return sum;
}

}  // namespace deepglow::win
