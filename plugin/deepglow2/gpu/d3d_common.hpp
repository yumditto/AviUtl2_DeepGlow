#pragma once
// gpu/ の共通: COM ポインタ・エラー文・フォーマット名
#include <d3d11_1.h>
#include <wrl/client.h>

#include <string>

namespace deepglow::win {

using Microsoft::WRL::ComPtr;

// 自前の作業用テクスチャの形式 (本体と同じ。S0 の実機ログで確認済み)
inline constexpr DXGI_FORMAT kWorkFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

std::wstring hr_text(const wchar_t* what, HRESULT hr);
// ログ用: DXGI_FORMAT の名前 (よく出るものだけ。ほかは番号)
std::wstring format_name(DXGI_FORMAT f);
// TYPELESS をビュー用の型付きフォーマットにする (型付きならそのまま)
DXGI_FORMAT typed_format(DXGI_FORMAT f);
// ログ用: テクスチャの大きさ・形式・用途
std::wstring desc_text(ID3D11Texture2D* tex);

}  // namespace deepglow::win
