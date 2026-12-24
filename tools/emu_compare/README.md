# emu_compare: 2 つの .auf2 を疑似 GPU で動かして比べる

GPU の無い環境で、作り直した `LuminaGlow.auf2` が基準の版 (1.4.0 の配布物) と同じ動きをするかを確かめる道具です。
1.4.1・1.4.2 は、これで 1.4.0 と一致するまで直しました (1.4.2 は定数の float の丸めまで同じ、画素も同じ)。
1.4.3 の軽量化 (光の無い所を飛ばす) は GPU への指示が変わるので、下の「画素で比べる」で 1.4.0 と画素まで同じことを確かめています。

## しくみ

- unicorn (CPU エミュレータ) で MinGW の `.auf2` をそのまま動かす (DLL の初期化 → `GetFilterPluginTable` → `func_proc_video`)
- D3D11 は偽物 (`emu_d3d.py`)。シェーダの実行はせず、`Dispatch` のたびに次を記録する
  - どのシェーダか (D3DCompile に渡された入口の名前)、スレッドグループ数
  - 読む画像・書く画像の大きさと形式、その画像をどのパスが書いたか (データの流れ)
  - 定数バッファ (1.4.0 の 960 バイト全部。1.4.3 で足した後ろの 32 バイトは比べない)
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

1.4.5 でグループの並びとプリセットの名前を変えたので、並びの違う版どうしでは、項目は並びを問わずに対応させ、
buttons.py は書く順番を問わず、プリセットの名前は選択肢の値 (0〜10) で対応させて比べます。

1.5.0 で項目を足した (絞り) ので、NEW にしかない項目は `LUMINA_NEW_ITEMS` (カンマ区切り) で指定します。
その項目は NEW の初期値のまま比べ、buttons.py はその項目の読み書きを除き、ログの「N 項目」からその分を引いて比べます。
診断のログの末尾に付く絞りの計画 (`| 絞り: 段=-1 …`、絞りを使っていないとき) も消して比べます。

```sh
export LUMINA_NEW_ITEMS=絞り::羽根の数,絞り::丸み,絞り::回転   # 1.4.7 と 1.5.0 を比べるとき
```

## 画素で比べる (replay.py / pixels.py)

パスの組み方を変える軽量化では GPU への指示そのものが変わるので、上の比べ方は使えません。
そのときは、記録したパスを CPU 上の Vulkan (Mesa の lavapipe) で本当に動かし、出力の画素を比べます。

```sh
sudo apt install mesa-vulkan-drivers glslang-tools
pip install vulkan numpy
python3 -I tools/emu_compare/pixels.py random 1 300   # ランダムな組み合わせ
python3 -I tools/emu_compare/pixels.py host 1 150     # 別のレイヤー・画像ファイル
python3 -I tools/emu_compare/pixels.py items          # 設定を 1 つずつ
python3 -I tools/emu_compare/pixels.py objects 1 60   # オブジェクトの余白・輪郭・画像ベースグロー・色収差を重点的に
PIXELS_PNG=/tmp/px python3 -I tools/emu_compare/pixels.py random 1 50  # 違った場面を PNG で残す
```

- シェーダは、それぞれの .auf2 が D3DCompile に渡した文を glslang で SPIR-V にして使う (版ごとのシェーダで動く)
- 本体の画像は試験用の絵 (円・細い線・明るい点)。範囲外の読み出しは 0 (D3D11 と同じ)
- 作業用の画像は最初 NaN で埋める。書いていない所を読むと出力に NaN が出て、違いとして見つかる (`REPLAY_INIT=zero` で 0 にする)
- 線形補間は D3D11 と同じく小数部を 1/256 に丸めて 4 点から作る (画素の中心ちょうどを読むと元の値そのものになる)。`REPLAY_SAMPLER=native` で lavapipe の補間をそのまま使う
- CPU では大きすぎる場面 (作業用テクスチャの合計が約 6,000 万画素を超えるもの) は飛ばす
- 実機の GPU とは補間の丸めなどが違うので、2 つの版が「同じ絵になるか」を比べる道具。実機の画素そのものではない

## 作業用テクスチャの量 (memory.py)

GPU のメモリの使い方は画素では比べられないので、生きている作業用テクスチャの量を数えます (S17)。

```sh
python3 -I tools/emu_compare/memory.py drag  "$LUMINA_NEW"   # 半径 100 → 900 → 100 とスライダーを動かす
python3 -I tools/emu_compare/memory.py multi "$LUMINA_NEW"   # 大きさの違うオブジェクト 3 つを毎フレーム描く
```

- drag: 戻した後に、今の大きさの分 (12 MB 前後) だけになっていること (1.4.3 までは 2.3 GB のまま)
- multi: 2 フレーム目から「作った数」が増えないこと (作り直していない)

## 絞り (アイリス) の確認 (iris_check.py / iris_samples.py、1.5.0)

絞りは FFT でたたみ込むので、前の版と比べる相手がありません。代わりに、式どおりかを確かめます。

```sh
python3 -I tools/emu_compare/iris_check.py 20                 # 20 通り (決まった 9 通り + ランダム)
python3 -I tools/emu_compare/iris_samples.py docs/S19_見本.png  # 見本画像 (本物のシェーダで描く)
IRIS_SET=edge python3 -I tools/emu_compare/iris_samples.py docs/S20_見本.png  # 1.5.1 の輪郭のくっきりの見本
```

- iris_check.py: 記録したパスを途中まで流して (replay の `upto`)、FFT に入る前の段の画像と、cs_iris_output の結果を取り出す。
  定数 (cbuffer IrisParams) から同じ式で形を numpy (倍精度) で作り直し、ふつうのたたみ込み (折り返しのない大きさ) をした答えと比べる。
  差が明るさの 0.3% (+ 値の 0.2%) を超える画素が 0 で、光の元の範囲の中に NaN (書いていない所) が無く、出力に NaN が無ければ OK
- replay.py は 1.5.0 から、glow.hlsl 以外のシェーダ (iris.hlsl) と、R32G32B32A32_FLOAT の作業用テクスチャも扱う
- 1.5.1 で絞りの定数が 1184 バイトになったので、replay.py の定数の置き場を 1 回 2048 バイトにした (前は 1024 で、はみ出した分が読めなかった)
- 1.4.7 と比べるときの `LUMINA_NEW_ITEMS` は 1.5.1 から `絞り::羽根の数,絞り::丸み,絞り::回転,絞り::輪郭のくっきり`

## なめらかに作る筋 (1.8.1)

段が少ない筋は 1.8.0 と作り方が違うので、`SMOOTH_STREAK=1` を付けると、その場面を分けて数えます (それ以外は全部一致するはず)。

```sh
SMOOTH_STREAK=1 python3 -I tools/emu_compare/sweep.py items      # LUMINA_ORIG は 1.8.0
SMOOTH_STREAK=1 python3 -I tools/emu_compare/pixels.py random 5 60
python3 -I tools/emu_compare/streak_samples.py docs/S24_見本.png  # 前の版と並べた見本
```

## 自作プリセットの確認 (user_preset_check.py、1.6.0)

```sh
python3 -I tools/emu_compare/user_preset_check.py   # 保存 → 適用で値が戻る、壊れたファイルでは何も書かない
```

- emu_d3d.py に仮のファイル置き場 (`e.vfs`) を足した (SHGetKnownFolderPath・CreateFileW・ReadFile・WriteFile など)。ドキュメントは `C:\Users\emu\Documents`、今の日時は `e.now`
- 1.6.1 の保存の窓: GetSaveFileNameW は `e.save_choice` (None でキャンセル) を選んだことにし、出したときの中身を `e.save_dialogs` に残す。
  窓はボタンの呼び出しのあとにスレッドのタイマー (SetTimer) で出すので、`e.fire_timers()` で本体のメッセージの処理の代わりをする
- 1.5.1 と比べるときの `LUMINA_NEW_ITEMS` は `プリセット::ファイル,プリセット::設定を保存`

## 1.7.0 (名前を LuminousGlow に)

- ファイルは `LuminousGlow.auf2`。比べるときのログの頭 (`[LuminousGlow]`) と、情報の文字列の名前の違いは compare.py の norm_log で問わない
- 1.6.1 と比べるときの `LUMINA_NEW_ITEMS` は `筋::色の種類`

## 画像の形の絞り (iris_shape_check.py、1.8.0)

```sh
python3 -I tools/emu_compare/iris_shape_check.py                                # 19 項目
IRIS_SET=shape python3 -I tools/emu_compare/iris_samples.py docs/S23_見本.png    # 見本 (docs/形の見本 の PNG を使う)
```

- 形 (ハートなど) を式で決めて画像にし、偽の本体に渡す。FFT の結果を、形を大きさ ρ0〜ρ1 で少しずつ足す別の求め方と比べる (プラグインの表は使わない)
- 偽の D3D に足したもの: 本体の画像を CPU に読む Map (`e.map_content(role, w, h)` が中身を返す。読んだ記録は `e.map_reads`)、
  画像への UpdateSubresource、GetFileAttributesExW、画像の大きさの指定 (`e.image_sizes`)、R16G16_UNORM
- 偽の msvcrt に tan を足した。1.7.0 までは無くて引数がそのまま返り、絞りの多角形の倍率がずれていた (前の版との比較は両方同じにずれるので結果は変わらない。S19・S20 の見本は描き直した)
- 1.7.0 と比べるときの `LUMINA_NEW_ITEMS` は `絞り::形,絞り::形の画像`

## 画像の大きさが違う版どうしを比べる (PIXELS_TOL・margin_samples.py、1.8.2)

1.8.2 は余白の決め方が違うので、出力の大きさが 1.8.1 と違い、画素は完全には一致しません。`PIXELS_TOL=1` を付けると、
中央の重なる所を比べ、差が 1/255 を超えた場面を数えます (1 を超えて白く飛ぶ所は、その値の 1% まで)。

```sh
PIXELS_TOL=1 python3 -I tools/emu_compare/pixels.py random 21 25     # LUMINA_ORIG は 1.8.1
PIXELS_TOL=1 python3 -I tools/emu_compare/pixels.py items 0 16       # 設定を 1 つずつ (16 に分けた 0 番目)
PIXELS_TOL=1 PIXELS_FORCE='グロー::出現=0' python3 -I tools/emu_compare/pixels.py random 61 20  # 全部の場面で出現を 0 に
python3 -I tools/emu_compare/margin_samples.py docs/S25_見本.png      # 前の版と並べた見本
```

- 余白が広がった場面では、前の版で切れていた縁の近くが明るくなるのは正しいので、暗くなった所だけを間違いとする。明るくなった場面の数と、
  前の版にしか無い外側に残っていた光 (狭めて失った光) の最大は、最後の行に出す
- ディザの粒の並びは画像の左上からの位置で決まるので、オブジェクトの場面ではディザを切って比べる
- sweep.py は GPU への指示を比べるので、1.8.1 と 1.8.2 の比較には使えない (1.8.2 以降どうしなら使える)
- user_preset_check.py に、動きの付いた値 (`e.refuse_moving` で本体が受け付けない場合も)・書き込みの失敗 (`e.write_fails`・`e.move_fails`)・
  プラグインの終了の確認を足した

## 限界

- sweep.py・buttons.py はシェーダそのものは動かさない (シェーダの文が同じことは別に確かめる)。シェーダを変えた版どうしは pixels.py で比べる
- 時間計測 (クエリの結果) や、本体が返す値の書式は偽物なので、実機の値とは違う

## 出力・レンズダート・レイヤーの形の絞り (output_check.py・iris_layer_check.py、1.9.0)

```sh
export LUMINA_NEW_ITEMS=絞り::レイヤーの指定,絞り::レイヤー,絞り::レイヤーの効果も使う,絞り::形の取り方,マスクのレイヤーの効果も使う,光の元::レイヤーの効果も使う,レンズダート::レイヤーの指定,レンズダート::レイヤー,レンズダート::レイヤーの効果も使う,レンズダート::端を繰り返す,レンズダート::光の色に染める,レンズダート::範囲の露出,レンズダート::範囲のガンマ,トーンマッピングの強さ,色空間::ガンマ   # 1.8.2 と比べるとき
python3 -I tools/emu_compare/output_check.py [tone|soft|gamma|dirt]       # 引数なしで全部
python3 -I tools/emu_compare/iris_layer_check.py [shape|route|view|nest]
python3 -I tools/emu_compare/output_samples.py docs/S26_見本.png
```

- output_check.py: 効果をかけない絵から、別に書いた式で「こうなるはず」の絵を作って比べる。差は 0.4〜1% (半精度と 8bit の補間の丸め) まで許す
- iris_layer_check.py: 形は iris_shape_check.py と同じ別の求め方・画像ファイルで渡したときの両方と比べる
- 偽の本体に足したもの:
  - `layer:番号+` (レイヤーの効果も反映)。`e.layer_effects = False` で、使えない本体のまねをする
  - `e.on_copy(dst, src)`: 画像を写す呼び出しの中で呼ぶ関数。その中で `e.run_nested(...)` を呼ぶと、本体が (別のスレッドから) この DLL の描画をもう 1 度呼ぶ場面になる
  - `replay.attach(e, content)`: プラグインが、シェーダで書いた画像を CPU に読むとき (レイヤーの形)、ここまでの記録を lavapipe で動かした中身を渡す

## 絞りの重なりと解像度 (iris_fine_check.py・iris_fine_samples.py、1.10.0)

```sh
export LUMINA_NEW_ITEMS=絞り::重なりの数,絞り::重なりの間隔,絞り::解像度   # 1.9.0 と比べるとき
PIXELS_FORCE='グロー::種類=2' python3 -I tools/emu_compare/pixels.py random 1 60   # 絞りだけを 1.9.0 と比べる
export REPLAY_MAX_TEXELS=200000000                                      # フルは FFT が大きいので、上限を上げる
python3 -I tools/emu_compare/iris_check.py 18                           # 自動の解像度。重なりの数を決めた 4 場面を含む
python3 -I tools/emu_compare/iris_fine_check.py 0/4                     # 1/2・フル。4 つに分けた 0 番目 (引数なしで全部)
python3 -I tools/emu_compare/iris_fine_samples.py docs/S27_見本.png
```

- iris_fine_check.py が見るもの: FFT の結果 (ふつうのたたみ込みと比べる)、内側のぼかし・色収差・広い光と合わせた結果、NaN、画面全体の明るさ、
  光の量の合計 (重なりの数・間隔・解像度を変えて 44 通り)、大きいテクスチャを作れないとき
- 偽の D3D に足したもの: `e.texture_limit` (1 枚がこのバイト数より大きいテクスチャは、メモリ不足で作れないことにする)
- 絞りの定数が 2320 バイトになったので、replay.py の定数の置き場を 1 回 4096 バイトにした
