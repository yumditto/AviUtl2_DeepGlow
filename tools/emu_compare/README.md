# emu_compare: 2 つの .auf2 を疑似 GPU で動かして比べる

GPU の無い環境で、作り直した `LuminaGlow.auf2` が基準の版 (1.4.0 の配布物) と同じ動きをするかを確かめる道具です。
1.4.1・1.4.2 は、これで 1.4.0 と一致するまで直しました (1.4.2 は定数の float の丸めまで同じ、画素も同じ)。

## しくみ

- unicorn (CPU エミュレータ) で MinGW の `.auf2` をそのまま動かす (DLL の初期化 → `GetFilterPluginTable` → `func_proc_video`)
- D3D11 は偽物 (`emu_d3d.py`)。シェーダの実行はせず、`Dispatch` のたびに次を記録する
  - どのシェーダか (D3DCompile に渡された入口の名前)、スレッドグループ数
  - 読む画像・書く画像の大きさと形式、その画像をどのパスが書いたか (データの流れ)
  - 定数バッファ 960 バイト全部
- シェーダの文 (glow.hlsl) が同じなので、この記録が全部同じなら、実機の出力も同じになる
- 本体の機能 (別のレイヤー・画像ファイル・オブジェクトの位置・ボタンの値の読み書き・ログ) も偽物で用意して比べる

## 使い方

```sh
pip install unicorn pefile keystone-engine
export LUMINA_ORIG=/path/to/LuminaGlow_v1.4.0.auf2   # 基準
export LUMINA_NEW=/path/to/build/plugin/LuminaGlow.auf2
python3 -I tools/emu_compare/sweep.py items          # 設定を 1 つずつ変える (初期値と、ほぼ全部オンの 2 通りから)
python3 -I tools/emu_compare/sweep.py sizes          # 画像の大きさ・フィルタオブジェクト
python3 -I tools/emu_compare/sweep.py random 1 2000  # ランダムな組み合わせ (種 1、2000 通り)
python3 -I tools/emu_compare/sweep.py host 1 400     # 別のレイヤー・画像ファイル・入力マスク
SWEEP_ALL=1 python3 -I tools/emu_compare/sweep.py random 2 1000  # 診断ログ・GPU 時間計測も混ぜる
python3 -I tools/emu_compare/buttons.py              # プリセット・初期値に戻す・設定をログに出す
```

最後の行が `0/… cases differ` なら全部一致です。違うときは、どのパスのどの値が違うかを出します。

## 画素で比べる (replay.py / pixels.py)

パスの組み方を変える軽量化では GPU への指示そのものが変わるので、上の比べ方は使えません。
そのときは、記録したパスを CPU 上の Vulkan (Mesa の lavapipe) で本当に動かし、出力の画素を比べます。

```sh
sudo apt install mesa-vulkan-drivers glslang-tools
pip install vulkan numpy
python3 -I tools/emu_compare/pixels.py random 1 300   # ランダムな組み合わせ
python3 -I tools/emu_compare/pixels.py host 1 150     # 別のレイヤー・画像ファイル
python3 -I tools/emu_compare/pixels.py items          # 設定を 1 つずつ
PIXELS_PNG=/tmp/px python3 -I tools/emu_compare/pixels.py random 1 50  # 違った場面を PNG で残す
```

- シェーダは、それぞれの .auf2 が D3DCompile に渡した文を glslang で SPIR-V にして使う (版ごとのシェーダで動く)
- 本体の画像は試験用の絵 (円・細い線・明るい点)。範囲外の読み出しは 0 (D3D11 と同じ)
- CPU では大きすぎる場面 (作業用テクスチャの合計が約 6,000 万画素を超えるもの) は飛ばす
- 実機の GPU とは補間の丸めなどが違うので、2 つの版が「同じ絵になるか」を比べる道具。実機の画素そのものではない

## 限界

- シェーダそのものは動かさない (シェーダの文が同じことは別に確かめる)。シェーダを変えた版どうしは、この道具では比べられない
- 時間計測 (クエリの結果) や、本体が返す値の書式は偽物なので、実機の値とは違う
