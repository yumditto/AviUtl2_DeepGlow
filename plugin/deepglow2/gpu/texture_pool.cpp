#include "texture_pool.hpp"

#include <algorithm>

namespace deepglow::win {

void TexturePool::reset(ID3D11Device* device) {
    items_.clear();
    device_ = device;
    frame_ = 0;
}

void TexturePool::begin_frame() {
    ++frame_;
    for (auto& t : items_) t->in_use = false;
}

PoolTexture* TexturePool::acquire(int width, int height, DXGI_FORMAT format, std::wstring& error) {
    if (!device_) return error = L"テクスチャ置き場にデバイスが無い", nullptr;
    if (width <= 0 || height <= 0) return error = L"テクスチャの大きさが 0", nullptr;
    for (auto& t : items_) {
        if (!t->in_use && t->width == width && t->height == height && t->format == format) {
            t->in_use = true;
            t->last_used = frame_;
            return t.get();
        }
    }
    auto t = std::make_unique<PoolTexture>();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &t->tex);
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
    items_.push_back(std::move(t));
    return items_.back().get();
}

void TexturePool::trim(std::uint64_t max_age) {
    std::erase_if(items_, [&](const std::unique_ptr<PoolTexture>& t) {
        return !t->in_use && frame_ - t->last_used > max_age;
    });
}

std::size_t TexturePool::bytes() const {
    std::size_t sum = 0;
    for (const auto& t : items_) sum += static_cast<std::size_t>(t->width) * static_cast<std::size_t>(t->height) * 8u;
    return sum;
}

}  // namespace deepglow::win
