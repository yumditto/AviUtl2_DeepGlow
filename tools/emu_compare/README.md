# emu_compare: 2 つの .auf2 を疑似 GPU で動かして比べる

GPU の無い環境で、作り直した `LuminaGlow.auf2` が基準の版 (1.4.0 の配布物) と同じ動きをするかを確かめる道具です。
1.4.1 は、これで 1.4.0 と一致するまで直しました。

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

## 限界

- シェーダそのものは動かさない (シェーダの文が同じことは別に確かめる)。シェーダを変えた版どうしは、この道具では比べられない
- 時間計測 (クエリの結果) や、本体が返す値の書式は偽物なので、実機の値とは違う
