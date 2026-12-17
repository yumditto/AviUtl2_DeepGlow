# CLAUDE.md

- 計算 (余白・段数・重みなど) は core/ に置き、tests/ にテストを足す。core/ は Windows / SDK ヘッダを include しない
- plugin/ は薄く保つ。GPU の処理は gpu/ のコンピュートシェーダで行い、本体の状態は必ず StateGuard で退避・復元する
- 処理は GPU 前提 (CPU の代替処理は作らない)。作業用テクスチャは TexturePool から借りる
- シェーダを書いたら tools/check_hlsl_reserved.py を通す (cbuffer Pass のような予約語の名前は実機の D3DCompile で失敗する)
- シェーダを足したら plugin/CMakeLists.txt の `_shaders` と CI の fxc 確認の `$entries` の両方に足す
- 画素は本体と同じ乗算済みα。設定項目の名前は保存に使われるので、出した後は変えない
- 実機でしか確かめられないことは docs/ に確認手順を書き、PR に「実機で見てほしいこと」を付ける
- グローの式 (glow.hlsl・core/glow_plan) を変えたら tools/simulate_glow.py も同じ式にそろえ、docs の見本画像を作り直す
- 本体の画像は R16G16B16A16_FLOAT・sRGB の値のまま・乗算済みα (S0/S1 の実機確認)。光はリニアで足す
- 新しい種類の設定項目 (色リスト・トラックバーグループなど) は本体の版によって読めず起動時に落ちることがある (S5)。使うときは確認用の版を別に作って実機で確かめてから。CI の deepglow_host_check で設定一覧を検査する
