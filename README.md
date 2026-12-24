# LuminousGlow for AviUtl2 (旧称 Lumina Glow・DeepGlow2)

AviUtl ExEdit2 用のフィルタプラグイン (.auf2)。After Effects の Deep Glow 2 に相当するグローを目指す。
オブジェクトのフィルタ効果としても、フィルタオブジェクト (画面全体) としても使う。専用のウィンドウは持たない。

**現在: 1.10.0 (絞りの重なりの数と間隔、元の解像度での計算)。** 実機での確認手順は [docs/S27_実機確認.md](docs/S27_実機確認.md) (本家にあって無かったものは [S26](docs/S26_実機確認.md)、全体の点検は [S25](docs/S25_実機確認.md)、アナモルフィックの縁は [S24](docs/S24_実機確認.md)、画像の形の絞りは [S23](docs/S23_実機確認.md)、名前の変更は [S22](docs/S22_実機確認.md)、自作プリセットは [S21](docs/S21_実機確認.md)、輪郭のくっきりは [S20](docs/S20_実機確認.md)、絞りは [S19](docs/S19_実機確認.md)、並びと名前は [S18](docs/S18_実機確認.md)、メモリは [S17](docs/S17_実機確認.md)、軽量化は [S16](docs/S16_実機確認.md)、作り直しは [S15](docs/S15_実機確認.md))、使い方は [docs/説明書.md](docs/説明書.md)。

> **1.4.1 以降は作り直した版です。実機の GPU では 1.4.0 と並べて確かめていないので、見た目が少しずれる可能性は残っています。**
> 1.0.0〜1.4.0 のソースは作業環境の移動で失われたため、残っていた S7 のソースから作り直しました。
> 作り直したあと、1.4.0 の配布物 (.auf2) と作り直した版を疑似 GPU で動かして比べ ([tools/emu_compare](tools/emu_compare/README.md))、違う所を 1.4.0 に合わせました。
> - GPU に出す指示 (どのシェーダを・どの大きさの画像で・どの定数で動かすか)、本体との受け渡し、ボタンが書く値、ログを、設定 1 つずつ・画像の大きさ・ランダムな組み合わせ・
>   別レイヤーや画像ファイルを使う場面の計 1 万通り以上とボタン 556 通りで比べ、全部一致 (1.4.2 は定数の float の丸めまでビット単位で同じ)
> - パスを CPU 上の Vulkan (lavapipe) で実際に動かした出力の画素も、700 場面以上で 1.4.0 と完全に同じ
> - 光の計算のシェーダは 1.4.0 から取り出した全文をもとにしています (1.4.3 で、光の無い所を飛ばす分岐だけを足しました。計算式は同じ)。1.4.0 で作った場面はそのまま開けます (設定名が同じため)
> - 1.4.3 の軽量化のあとも、出力の画素は 1.4.0 と完全に同じです (1,900 場面以上。下の S16)

AE の Deep Glow 2 の機能はすべて日本語名で入れる (対応表は下のスケジュール)。

## 構成

```
core/             環境に依存しない計算 (余白・段数など)。Linux でもテストできる
tests/            core の単体テスト
plugin/           AviUtl2 プラグイン層 (Windows 専用、薄く保つ)
  deepglow2/      plugin_main (設定項目・フィルタ処理) / log
  deepglow2/gpu/  本体の D3D11 を借りて処理する部分 (pipeline・state_guard・texture_pool・gpu_timer)
  deepglow2/shaders/glow.hlsl  グローのコンピュートシェーダ (1.4.0 の配布物から取り出したもの + 1.4.3 の飛ばす分岐)
tools/            check_hlsl_reserved.py (予約語の検査)・simulate_glow.py (同じ式を CPU で試算)
third_party/aviutl2_sdk/  AviUtl ExEdit2 Plugin SDK のヘッダ (MIT。VERSION.txt に取り込んだ版)
third_party/agx/  glow.hlsl の AgX の近似式のもと (MIT。ライセンス文だけ)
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
| S7 | レンズダート (自動生成 / 画像)・画像ベースグロー (画像ファイル / 別のレイヤー、置き換え / 乗算 / 加算) | Lens Dirt Texture / Image Based Glow |
| S8 | 最適化: 段を中心に揃えて余白をなくす・広げる量 | |
| S9 | 1.0.0: プリセット・初期値に戻す (ボタン)・説明書・配布 | Reset Main / Reset Input |
| S10 | 1.1.0: 光条・光の出る範囲・ちらつき・位置マスク | |
| S11 | 1.2.0: 色空間・瞬き・品質と軽量化 | |
| S12 | 1.3.0: 名前を Lumina Glow に・分類を「光効果」に・設定名を短く | |
| S13・S14 | 1.4.0: 光芒・輪郭・出現・段 0 を合成で作る最適化 | |
| S15 | 1.4.1・1.4.2: S7 のソースから作り直し、1.4.0 と画素まで同じに (上の注意を参照) | |
| S16 | 1.4.3: 見た目を変えない軽量化。光の元が 0 の所 (オブジェクトの余白) を飛ばす・光芒/光条のときの写し直しを省く | |
| S17 | 1.4.4: スライダーで値を上げてから戻しても重いまま・本体が落ちる、を修正 (要らなくなった作業用テクスチャをすぐ手放す) | |
| S18 | 1.4.5〜1.4.7: グループをよく使う順に並べ替え・プリセットの名前を元の意味のカタカナ英語に (値・見た目は同じ) | |
| S19 | 1.5.0: 絞り (アイリス)。光をレンズの絞りの形 (羽根の数・丸み・回転) に広げる。FFT のたたみ込み | Iris |
| S20 | 1.5.1: 絞りの輪郭のくっきり。段ごとに縁のくっきりした多角形を重ねる | Iris |
| S21 | 1.6.0〜1.6.1: 自作プリセット。設定をファイル (.lgpreset) に保存し (1.6.1 で保存先・名前を選べるように)、「カスタム (ファイル)」で読み込む | - |
| S22 | 1.7.0: 名前を LuminousGlow に。アナモルフィックの色の種類 (指定の色 / 元画像) | - |
| S23 | 1.8.0: 絞りの形を画像から作る (ハート・星など)。使わない欄を隠す確認用の版 | - |
| S24 | 1.8.1: 半径が小さいときのアナモルフィックの階段状の縁を直す。使わない欄を隠すのを通常版に | - |
| S25 | 1.8.2: 全体の点検。光が画像の端で四角く切れるのと、動きを付けた値のプリセットを直す。余白を左右・上下別に決め、読み取りを減らして軽くする | - |
| S26 | 1.9.0: 本家のマニュアルの設定と全部比べ、無かったものを足す。絞りの形をレイヤーから・レンズダートの色/範囲/繰り返し/レイヤー・トーンマッピング 5 種類と強さ・確認用の表示・ソフトライト・ガンマの指定 | Iris Layer / Lens Dirt (Texture Layer・Inherit Glow Color・Matte Exposure/Gamma・Repeat Edges) / Tone Mapping (Hable・Reinhard・Reinhard 2・Clamp Chroma・Mix) / View / Soft Light |
| S27 | 1.10.0: 絞りの重なりの数と間隔。絞りを元の解像度で計算して、形の縁や細かい模様をぼかさない (1 行を分けて計算する大きい FFT) ← 今ここ | Iris Iterations / Radii Easing / Quality (Extreme) |

## ビルド

```sh
# core とテスト (Linux / Windows)
cmake -S . -B build && cmake --build build && ctest --test-dir build

# プラグイン (Windows, MSVC)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 && cmake --build build --config Release
# → build/plugin/Release/LuminousGlow.auf2 と LuminousGlow_NoButtons.auf2

# プラグインのコンパイル確認 (Linux → MinGW)
cmake -S . -B build-mingw -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake -DDEEPGLOW_BUILD_TESTS=OFF
cmake --build build-mingw
```
