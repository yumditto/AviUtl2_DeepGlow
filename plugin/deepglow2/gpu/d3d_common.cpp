#include "d3d_common.hpp"

#include <cwchar>

namespace deepglow::win {

std::wstring hr_text(const wchar_t* what, HRESULT hr) {
    wchar_t buf[200];
    std::swprintf(buf, 200, L"%ls 失敗 hr=0x%08lX", what, static_cast<unsigned long>(hr));
    return buf;
}

DXGI_FORMAT typed_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        default: return f;
    }
}

std::wstring format_name(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return L"R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R16G16B16A16_UNORM: return L"R16G16B16A16_UNORM";
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return L"R16G16B16A16_TYPELESS";
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return L"R32G32B32A32_FLOAT";
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return L"R32G32B32A32_TYPELESS";
        case DXGI_FORMAT_R8G8B8A8_UNORM: return L"R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return L"R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return L"R8G8B8A8_TYPELESS";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return L"B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return L"B8G8R8A8_TYPELESS";
        case DXGI_FORMAT_R10G10B10A2_UNORM: return L"R10G10B10A2_UNORM";
        case DXGI_FORMAT_R11G11B10_FLOAT: return L"R11G11B10_FLOAT";
        case DXGI_FORMAT_R32_FLOAT: return L"R32_FLOAT";
        default: break;
    }
    wchar_t buf[32];
    std::swprintf(buf, 32, L"DXGI_FORMAT(%d)", static_cast<int>(f));
    return buf;
}

std::wstring desc_text(ID3D11Texture2D* tex) {
    if (!tex) return L"null";
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    wchar_t buf[200];
    std::swprintf(buf, 200, L"%ux%u %ls mip=%u array=%u msaa=%u bind=0x%X misc=0x%X", d.Width, d.Height,
                  format_name(d.Format).c_str(), d.MipLevels, d.ArraySize, d.SampleDesc.Count, d.BindFlags,
                  d.MiscFlags);
    return buf;
}

}  // namespace deepglow::win
