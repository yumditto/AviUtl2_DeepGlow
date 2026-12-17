# AviUtl2_DeepGlow (DeepGlow2 for AviUtl2)

AviUtl ExEdit2 用のフィルタプラグイン (.auf2)。After Effects の Deep Glow 2 に相当するグローを目指す。
オブジェクトのフィルタ効果としても、フィルタオブジェクト (画面全体) としても使う。専用のウィンドウは持たない。

**現在: S7 (レンズダート・画像ベースグロー)。** 実機での確認手順は [docs/S7_実機確認.md](docs/S7_実機確認.md)、見本は [docs/S7_試算.png](docs/S7_試算.png)。

AE の Deep Glow 2 の機能はすべて日本語名で入れる (対応表は下のスケジュール)。

## 構成

```
core/             環境に依存しない計算 (余白・段数など)。Linux でもテストできる
tests/            core の単体テスト
plugin/           AviUtl2 プラグイン層 (Windows 専用、薄く保つ)
  deepglow2/      plugin_main (設定項目・フィルタ処理) / log
  deepglow2/gpu/  本体の D3D11 を借りて処理する部分 (pipeline・state_guard・texture_pool・gpu_timer)
  deepglow2/shaders/glow.hlsl  グローのコンピュートシェーダ
tools/            check_hlsl_reserved.py (予約語の検査)・simulate_glow.py (同じ式を CPU で試算)
third_party/aviutl2_sdk/  AviUtl ExEdit2 Plugin SDK のヘッダ (MIT。VERSION.txt に取り込んだ版)
```

## 実装スケジュール

| 段階 | 内容 | Deep Glow 2 で言うと |
|---|---|---|
| S0 | SDK 確認・雛形。本体の画像は R16G16B16A16_FLOAT・SRV/RTV/UAV 可 (実機確認済み) | |
| S1 | GPU 基盤。本体の値は sRGB のまま・乗算済みα (実機確認済み) | |
| S2 | コアのグロー: 半径・露出・しきい値・しきい値の幅・減衰 (実機確認済み) | Radius / Exposure / Threshold / Threshold Smooth |
| S3 | 形と品質: グローの種類 (指数/ガウス)・縦横比・角度・ぼかしの品質・ダウンサンプリング・画像を広げる。S3.1 で縦横比のガクつきを修正し、アナモルフィックの筋を追加 (実機確認済み) | Glow Mode / Aspect Ratio / Quality (+ 独自: アナモルフィック) |
| S4 | 入力: しきい値の種類・彩度の偏り・入力マスク (レイヤーのアルファ/輝度)・ガンマ補正 (実機確認済み。レイヤー番号は画面の番号 − 1、非表示レイヤーもマスクに使える) | Threshold Mode / Saturation Bias / Input Masking / Gamma Correction |
| S5 | 色: 色収差 (半径 True / ずらし)・R/G/B 半径倍率・ティント (乗算/オーバーレイ/カラー化/マルチカラー) (実機確認済み) | Chromatic Aberration / RGB Radius Multipliers / Tint |
| S6 | 出力: 合成モード・トーンマッピング・表示・元画像の不透明度・アンマルチ・ディザ (実機確認済み。0.5.1 で文字の縁の暗い筋を修正) | Blend Mode / Tone Mapping / View / Source Opacity / Unmult |
| S7 | レンズダート (自動生成 / 画像)・画像ベースグロー (画像ファイル / 別のレイヤー、置き換え / 乗算 / 加算) ← 今ここ | Lens Dirt Texture / Image Based Glow |
| S8 | 最適化 | |
| S9 | UI 整理 (グループのリセット)・プリセット・説明書・配布 | Reset Main / Reset Input |

## ビルド

```sh
# core とテスト (Linux / Windows)
cmake -S . -B build && cmake --build build && ctest --test-dir build

# プラグイン (Windows, MSVC)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 && cmake --build build --config Release
# → build/plugin/Release/DeepGlow2.auf2

# プラグインのコンパイル確認 (Linux → MinGW)
cmake -S . -B build-mingw -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake -DDEEPGLOW_BUILD_TESTS=OFF
cmake --build build-mingw
```
