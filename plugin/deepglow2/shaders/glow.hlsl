// S2: コアのグロー (すべてコンピュートシェーダ、8x8 スレッド)
//
//   cs_prefilter : 本体の画像 → base (元画像の写し。大きさも中身も本体と同じ sRGB の乗算済みα。1.8.2 で余白を付けるのをやめた)
//                              + 段 0 (余白を付けた大きさ。リニアに直し、しきい値・彩度の偏り・入力マスクで光る部分を取り出したもの)
//   cs_down      : 段 i → 段 i+1 (1/2 に縮小。品質で 13 タップ / 線形補間 1 回)
//   cs_warp      : キャンバスの段 0 → 光の層の作業空間 (縦横比・角度で軸ごとに縮めて回した空間。
//                  1 画素が覆う長さぶん読んで平均。変換なしの層は余白を付けて写すだけ)
//   cs_upcombine : 小さい段から順に「その段をガウスでぼかしたもの × 重み + 1 つ小さい段を拡大したもの」を足し上げる。
//                  ガウスは S11 からここで 2 次元のまま読む (縦横 2 回のパスと途中の画像が要らない)。
//                  色収差 (ずらし) はここで、段の R / B を読む位置をずらす (芯の段は 0、外側の段ほど大きく)
//   cs_shine     : 光芒 (S13)。中心へ向かって読む放射状のぼかし 1 回分 (縮めた画像で 3 回重ねる)
//   cs_composite : base + グロー + 筋 + 光条の線 (S11: 線ごとの作業空間から直接読む) + 光芒 → 書き込み先 (入力の色空間に戻す)
//
// 色空間 (S11): 本体の値 → 転送関数でリニア → 計算の色空間 (行列)。光はすべて計算の色空間のリニアで作り、
// 出力は逆の順で入力の色空間に戻す。既定 (sRGB・入力と同じ) ならこれまでと同じ計算

//
// 本体の画像は sRGB の値のまま (S1 の実機確認で 808080 → 0.502)。光はリニアで足す。
// 画素は乗算済みα。読む側は SRV、書く側は UAV (型付き UAV の読み込みは使わない)
Texture2D<float4> tex0 : register(t0);
Texture2D<float4> tex1 : register(t1);  // cs_prefilter: 入力マスク
Texture2D<float4> tex2 : register(t2);  // cs_composite: 筋の層 / cs_prefilter: 画像ベースグローの画像
Texture2D<float4> tex3 : register(t3);  // cs_composite: グローの入力 (表示 = グローの入力のとき)
Texture2D<float4> tex4 : register(t4);  // cs_composite: レンズダートの画像
Texture2D<float4> tex5 : register(t5);  // cs_composite: 広い光 (レンズダート用。外側の段だけを足し上げたもの)
Texture2D<float4> tex6 : register(t6);  // cs_composite: 光条の線 1〜6 (それぞれの作業空間) (S11)
Texture2D<float4> tex7 : register(t7);
Texture2D<float4> tex8 : register(t8);
Texture2D<float4> tex9 : register(t9);
Texture2D<float4> tex10 : register(t10);
Texture2D<float4> tex11 : register(t11);
Texture2D<float4> tex12 : register(t12);  // cs_composite: 光芒 (キャンバスを縮めた大きさ、計算のリニア) (S13)
Texture2D<float4> tex13 : register(t13);  // cs_composite: 丸いグローの段 0 (= キャンバスの段 0。段 0 を合成で作るとき) (S14)
RWTexture2D<float4> out0 : register(u0);
RWTexture2D<float4> out1 : register(u1);
SamplerState lin_border : register(s0);    // 線形補間、範囲外は 0 (透明)
SamplerState point_border : register(s1);  // 補間なし、範囲外は 0 (ダウンサンプリングの「ブロック」)

cbuffer GlowParams : register(b0) {
    int2 src_size;  // 読む画像の大きさ
    int2 dst_size;  // 書く画像の大きさ
    int2 offset;    // cs_prefilter・cs_composite: キャンバスで元画像を置く位置 (= 余白)
    int flags;      // cs_down: 2 = 13 タップ / cs_upcombine: 1 = 小さい段を足す, 2 = テント, 4 = 色収差 (ずらし),
                    //                                            8 = 色収差は平行 (無ければ放射状)
                    // cs_composite: 1 = グローのみ, 4 = 補間なしで拡大, 8 = 筋を足す,
                    //               光条の線の数 (flags >> 6) & 7, 1 << 13 = 丸いグローを 3 次 B スプラインで拡大,
                    //               1 << 14 = 広い光を 3 次 B スプラインで拡大 (S11),
                    //               ティント (flags >> 11) & 3: 0 = なし, 1 = オーバーレイ, 2 = カラー化, 3 = ソフトライト (1.9.0)
                    //               合成モード (flags >> 15) & 3: 0 = 加算, 1 = スクリーン, 2 = 比較(明)
                    //               1 << 17 = グローの入力を表示, 1 << 18 = アンマルチしない,
                    //               1 << 21 = ディザ (トーンマッピングは out_p.x。1.9.0),
                    //               1 << 22 = レンズダート, 1 << 23 = レンズダートは自動生成
                    // cs_warp: 16 = 追加のしきい値, 32 = 瞬き (tw_a, tw_b) (S11)
                    // cs_shine: 16 = 追加のしきい値 (p0.x, p0.y) (S13)
                    // cs_prefilter: 1 << 14 = 光の元 = このオブジェクトの輪郭 (edge_p。混ぜ方は (flags >> 12) & 3) (S13)
                    // cs_composite: 1 << 9 = 光芒を足す (tex12) (S13)
                    //               1 << 10 = 丸いグローの段 0 をここで作る (tex13 = 段 0, tex1 = 段 1 の足し上げ) (S14)
                    // cs_composite: 光の出る範囲 (flags >> 28) & 3: 0 = 両方, 1 = 外側だけ, 2 = 内側だけ,
                    //               1 << 24 = 瞬き (レンズダート) (S11),
                    //               1 << 30 = 元画像もちらつかせる (p0.w を掛ける)
                    //               位置マスクの形 (flags >> 25) & 3: 0 = なし, 1 = 線形, 2 = 円形, 3 = 長方形,
                    //               1 << 27 = 位置マスクを反転 (cs_prefilter なら光の元に、cs_composite なら出た光に掛ける)
                    // cs_prefilter: 64 = 入力マスク, 128 = マスクは輝度 (無ければアルファ), 256 = マスクを反転,
                    //               しきい値の種類 (flags >> 9) & 3: 0 = 最大成分, 1 = 輝度, 2 = RGB ごと
                    //               画像ベースグロー (flags >> 12) & 3: 0 = なし, 1 = 置き換え, 2 = 乗算, 3 = 加算
                    // cs_upcombine: 16 = 横のぼかしは別の重み (l0_m, l0_c.x) (1.8.1)
    int taps;       // cs_warp: 読む回数
    float4 p0;      // cs_prefilter: (しきい値, しきい値の幅, 彩度の偏り, -) / cs_upcombine: (重み R, G, B, -)
                    // cs_composite: (元画像の不透明度, 筋の段の幅 [px] (1.8.1), 強さ, 元画像のちらつきの倍率)
                    // cs_warp: (追加のしきい値 [リニア], しきい値の幅, -, -)
    float4 p1;      // cs_warp: (読む間隔 x, y [キャンバス px], なめらかさ 0〜1 (1.8.1), -)
                    // cs_down: (段の中心合わせのずれ o x, y, -, -)
                    // cs_composite: 広い光の段の uv = 段 0 の px × p1.xy + p1.zw
                    // cs_shine: 1 回目だけ、光芒の画像の左上の位置 x, y [キャンバスの px] (1.8.2)
                    // cs_upcombine: 色収差 (平行のずれ u, v [uv], 放射状の率, -)。どれもこの段の分 (段の位置を掛けたもの)
    // 光の層の変換 (L0 = 丸いグロー or cs_warp の対象の層, L1 = 筋 / cs_prefilter では L1 = 入力マスク、L0 = 画像ベースグローの置き方)
    float4 l0_m;    // cs_warp: B (作業空間 → キャンバス) / cs_composite: A (キャンバス → 作業空間)。(m00, m01, m10, m11)
                    // cs_upcombine: 横のぼかしの (中心の重み, 1 つ目の組の位置, 重み, 2 つ目の組の位置)、l0_c.x = 2 つ目の組の重み
    float4 l0_c;    // (キャンバスの中心 x, y, 作業空間での中心の位置 x, y)
    float4 l0_s;    // cs_warp: (1 / 作業空間の幅, 1 / 高さ, 1 / キャンバスの幅, 1 / 高さ)
                    // cs_composite: 読む段の uv = 段 0 の px × l0_s.xy + l0_s.zw (l1_s も同じ)
                    // cs_upcombine (l1_c): (小さい段の画素の位置のずれ x, y, この段でのキャンバス中心の uv x, y)
    float4 l1_m;
    float4 l1_c;
    float4 l1_s;
    float4 streak_color;  // cs_composite: 筋の色 (リニア) × 強さ、a = 筋の拡大のなめらかさ 0〜1 (1.8.1)
    float4 tint;          // cs_composite: オーバーレイ・カラー化の色 (リニア) と強さ (a)
    // レンズダート (cs_composite): 画像の置き方 (layer_uv と同じ形) と (強さ, シード, 自動生成の粒の大きさ [px], -)
    float4 dirt_m;
    float4 dirt_c;
    float4 dirt_s;
    float4 dirt_p;
    float4 rays_color;  // cs_composite: 光条の色 (リニア) × 強さ (S10)
    // 位置マスク (S10): (中心 x, y [キャンバスの px], cos, sin), (幅/2, 高さ/2, ぼかし [px], 強さ)
    float4 pmask_a;
    float4 pmask_b;
    // 色空間 (S11): (転送関数 0 = sRGB, 1 = べき (γ = cs_p.y), 2 = そのまま, γ, 原色の変換 1 / 0, -)
    float4 cs_p;
    float4 cs_to0, cs_to1, cs_to2;        // 入力のリニア RGB → 計算の RGB (行)
    float4 cs_from0, cs_from1, cs_from2;  // 計算の RGB → 入力のリニア RGB (行)
    float4 luma_in;                       // 入力の RGB の輝度の係数 (しきい値・入力マスク)
    float4 luma_w;                        // 計算の RGB の輝度の係数 (トーンマッピング・カラー化)
    // 瞬き (S11): (強さ, 速さ [回/秒], 細かさ [px], 種), (時刻 [秒], 模様の位置を決めるときに足す x, y [px], -)
    float4 tw_a;
    float4 tw_b;
    // cs_upcombine のガウス (S11): (中心の重み, 1 つ目の組の位置, 重み, 2 つ目の組の位置), (2 つ目の組の重み, 組の数, -, -)
    float4 bk0;
    float4 bk1;
    // cs_composite: (丸いグローの段の大きさ w, h, 広い光の段の大きさ w, h) (B スプラインの拡大用)
    float4 tex_sz;
    // cs_composite: 光条の線ごとの読み方 (cs_composite の丸いグローと同じ: A, 段の uv = 段 0 の px × s.xy + s.zw)
    float4 ray_m[6];
    float4 ray_c[6];
    float4 ray_s[6];
    // 光芒 (S13)
    float4 shine_a;      // cs_shine: (中心 x, y [光芒の画像の左上からの px], 1 タップごとの log の歩み, 1 タップごとの重みの減り方)
    float4 shine_b;      // cs_shine: (光芒の画像が覆う幅, 高さ [キャンバスの px], 読む画像の uv / px (x, y))
                         // cs_composite: (光芒の画像の左上 x, y, 覆う幅, 高さ [キャンバスの px]) (1.8.2)
    float4 shine_c;      // cs_composite: (中心 x, y, ムラ 0〜1, ムラの本数)
    float4 shine_d;      // cs_composite: (ムラの時刻 × 速さ, シード, 光芒の画像の幅, 高さ)
    float4 shine_color;  // cs_composite: 光芒の色 (計算のリニア) × 強さ
    // 輪郭 (S13): cs_prefilter: (太さ [px], 位置 0 = 内側 / 1 = 中央 / 2 = 外側, -, -)
    float4 edge_p;
    // 段 0 を合成で作る (S14): (段 0 の幅, 高さ, 段 1 へのずれ x, y), (段 1 の幅, 高さ, テント 1 / 線形補間 0, -), 段 0 の重み (RGB)
    float4 fuse_a;
    float4 fuse_b;
    float4 fuse_w;
    // S16: 光の元がちょうど 0 になる所を読まない。(x0, y0, x1, y1) [書く側の px] の外では、
    // cs_prefilter・cs_down は 0 を書き、cs_upcombine・cs_composite (段 0 を作るとき) はその段のぼかしを 0 とする。
    // 外では読んでも 0 しか無い範囲を C++ (core の level_rects) で求めて渡すので、結果は読んだときと同じ。既定は全体
    float4 act;
    // S16: cs_prefilter はこの範囲 [キャンバスの px] の外を書かない。
    // 光の元を他の処理 (光芒・光条・筋) が読まず、外が全部 0 のときだけ C++ が狭める。既定は全体
    float4 wr;
    // 1.9.0: cs_composite: (トーンマッピングの種類, 強さ 0〜1, レンズダートを光の色に染める 0〜1,
    //                       確認用の表示 0 = なし, 4 = レンズダートの画像, 5 = レンズダートの範囲, 6 = レンズダートの光だけ)
    float4 out_p;
    // 1.9.0: cs_composite: レンズダートの (範囲の露出の倍率, 1 / 範囲のガンマ, 端を繰り返す 1 / 0, 範囲の調整をする 1 / 0)
    float4 dirt_q;
};

bool in_rect(uint2 id, float4 r) {
    float2 p = float2(id);
    return all(p >= r.xy) && all(p < r.zw);
}
bool in_act(uint2 id) { return in_rect(id, act); }

// キャンバスの画素中心 → 層の作業空間の uv
float2 layer_uv(float2 xy, float4 m, float4 c, float4 sz) {
    float2 x = xy + 0.5 - c.xy;
    float2 u = float2(m.x * x.x + m.y * x.y, m.z * x.x + m.w * x.y) + c.zw;
    return u * sz.xy;
}

float max3(float3 c) { return max(c.r, max(c.g, c.b)); }

// 作業用の画像 (R16G16B16A16_FLOAT) に入るいちばん大きい値。これを超えると Inf になり、ぼかしで周りに広がる (1.8.2)
static const float kMaxHalf = 65504.0;
float3 cap3(float3 c) { return min(c, float3(kMaxHalf, kMaxHalf, kMaxHalf)); }
// 本体の画像に混ざった NaN は 0、Inf は表せるいちばん大きい値にする (1.8.2)。普通の値はそのまま。
// 1 画素でも NaN があると、段の足し上げで画面全体の光が消える。NaN かどうかはビットで見る (最適化で消えないように)
float4 finite4(float4 c) {
    c = ((asuint(c) & 0x7fffffffu) > 0x7f800000u) ? float4(0.0, 0.0, 0.0, 0.0) : c;
    return clamp(c, -kMaxHalf, kMaxHalf);
}

// 位置マスク (S10): キャンバスの画素 xy での光の倍率 (1 - 強さ 〜 1)。core の position_mask_value と同じ式
float position_mask(float2 xy) {
    int shape = (flags >> 25) & 3;
    if (shape == 0) return 1.0;
    float2 d = xy + 0.5 - pmask_a.xy;
    float2 l = float2(pmask_a.z * d.x + pmask_a.w * d.y, -pmask_a.w * d.x + pmask_a.z * d.y);
    float2 h = max(pmask_b.xy, 0.5);
    float sdf;
    if (shape == 1) {
        sdf = l.x;  // 線形: 角度の向きへ行くほど弱まる
    } else if (shape == 2) {
        sdf = (length(l / h) - 1.0) * min(h.x, h.y);  // 円形 (楕円)
    } else {
        float2 q = abs(l) - h;  // 長方形
        sdf = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
    }
    float t = saturate(0.5 - sdf / max(pmask_b.z, 0.5));
    float v = t * t * (3.0 - 2.0 * t);
    if ((flags & (1 << 27)) != 0) v = 1.0 - v;
    return 1.0 - saturate(pmask_b.w) * (1.0 - v);
}

// sRGB ⇔ リニア。1 を超える値 (HDR) も同じ式を延ばして扱う。負の値は 0
float3 srgb_to_linear(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.04045) ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 linear_to_srgb(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.0031308) ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}


// 色空間 (S11)
float3 dec(float3 c) {  // 入力の値 → 入力のリニア
    c = max(c, 0.0);
    if (cs_p.x < 0.5) return srgb_to_linear(c);
    if (cs_p.x < 1.5) return pow(c, cs_p.y);
    return c;
}
float3 enc(float3 c) {  // 入力のリニア → 入力の値
    c = max(c, 0.0);
    if (cs_p.x < 0.5) return linear_to_srgb(c);
    if (cs_p.x < 1.5) return pow(c, 1.0 / cs_p.y);
    return c;
}
float3 to_work(float3 c) {
    return (cs_p.z > 0.5) ? float3(dot(cs_to0.xyz, c), dot(cs_to1.xyz, c), dot(cs_to2.xyz, c)) : c;
}
float3 from_work(float3 c) {
    return (cs_p.z > 0.5) ? float3(dot(cs_from0.xyz, c), dot(cs_from1.xyz, c), dot(cs_from2.xyz, c)) : c;
}
float3 decode_w(float3 c) { return to_work(dec(c)); }    // 入力の値 → 計算のリニア
float3 encode_w(float3 c) { return enc(from_work(c)); }  // 計算のリニア → 入力の値 (色域の外の負の成分は 0)
float luma_input(float3 c) { return dot(c, luma_in.xyz); }
float luma_work(float3 c) { return dot(c, luma_w.xyz); }

// 画素位置から 0〜1 の疑似乱数 (ディザ・レンズダート・瞬き用)
float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

// 瞬き (S11): 1 つの点 (key) の、時刻 t での光り方 (0〜1)。点ごとに速さ・始まりが違い、1 回ごとに強さも違う。
// sin^4 の山なので、ほとんどの時間は暗く、ときどき鋭く光る (キラキラ)
float twinkle_node(float2 key, float t, float speed) {
    float rate = speed * lerp(0.6, 1.4, hash12(key + 1.7));
    float x = t * rate + hash12(key + 5.1) * 7.0;
    float cyc = floor(x);
    float f = x - cyc;
    float amp = lerp(0.35, 1.0, hash12(key + float2(cyc * 0.731, cyc * 1.379)));
    float sn = sin(3.14159265 * f);
    sn *= sn;
    return amp * sn * sn;
}
// 瞬きの倍率: 強さ 0 → 1、強さ 1 → 0〜1.5 (光った瞬間は普段の 1.5 倍)
float twinkle_gain(float v) { return 1.0 - tw_a.x + tw_a.x * 1.5 * v; }
// 位置 (キャンバスの px) ごとの瞬き。細かさ (px) のマスごとに違う時刻で光る。隣のマスとは境目の近くだけで混ぜる。
// tw_b.yz = 1.8.1 までの余白との差 (余白の決め方を変えても、マスの置き方は前と同じ。1.8.2)
float twinkle_field(float2 px) {
    float2 g = (px + tw_b.yz) / max(tw_a.z, 1.0) - 0.5;
    float2 i = floor(g);
    float2 w = smoothstep(0.25, 0.75, g - i);
    float2 sd = tw_a.w * float2(13.17, 7.31);
    float a = twinkle_node(i + sd, tw_b.x, tw_a.y);
    float b = twinkle_node(i + float2(1.0, 0.0) + sd, tw_b.x, tw_a.y);
    float c = twinkle_node(i + float2(0.0, 1.0) + sd, tw_b.x, tw_a.y);
    float d = twinkle_node(i + float2(1.0, 1.0) + sd, tw_b.x, tw_a.y);
    return twinkle_gain(lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y));
}

// 3 次 B スプラインで拡大して読む (線形補間 4 回)。縮めた段を大きく引き伸ばすときの四角いムラを消す (S11)
float3 sample_bspline(Texture2D<float4> t, float2 uv, float2 size) {
    float2 p = uv * size - 0.5;
    float2 i = floor(p);
    float2 f = p - i;
    float2 f2 = f * f, f3 = f2 * f;
    float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float2 w3 = f3 / 6.0;
    float2 g0 = w0 + w1, g1 = w2 + w3;
    float2 h0 = (i - 0.5 + w1 / g0) / size;  // 画素 i-1, i の組 (画素中心 = 番号 + 0.5)
    float2 h1 = (i + 1.5 + w3 / g1) / size;  // 画素 i+1, i+2 の組
    return g0.y * (g0.x * t.SampleLevel(lin_border, float2(h0.x, h0.y), 0).rgb + g1.x * t.SampleLevel(lin_border, float2(h1.x, h0.y), 0).rgb) +
           g1.y * (g0.x * t.SampleLevel(lin_border, float2(h0.x, h1.y), 0).rgb + g1.x * t.SampleLevel(lin_border, float2(h1.x, h1.y), 0).rgb);
}

// 3 次 B スプライン (中心からの距離 t [画素]。足すと 1)
float bspline(float t) {
    t = abs(t);
    float a = max(2.0 - t, 0.0), b = max(1.0 - t, 0.0);
    return (a * a * a - 4.0 * b * b * b) / 6.0;
}

// 筋を拡大して読む (1.8.1)。縮めてある横だけ、線形補間から 3 次 B スプラインへ k の割合だけ寄せる (縦は線形補間のまま)。
// 強い筋では薄い裾まで見えるので、補間の粗い GPU の線形補間で組にせず、画素の中心を 4 回読む
float3 sample_streak(Texture2D<float4> t, float2 uv, float width, float k) {
    float p = uv.x * width - 0.5;
    float i = floor(p);
    float f = p - i;
    float3 s = float3(0.0, 0.0, 0.0);
    [unroll] for (int n = -1; n <= 2; ++n) {
        float d = abs(float(n) - f);
        s += t.SampleLevel(lin_border, float2((i + float(n) + 0.5) / width, uv.y), 0).rgb * lerp(max(1.0 - d, 0.0), bspline(d), k);
    }
    return s;
}

// なめらかなしきい値 (Unity の Bloom と同じ式)。br の明るさの何割を残すか
float soft_threshold(float br, float threshold, float soft) {
    float k = max(threshold * saturate(soft), 1e-5);
    float rq = clamp(br - threshold + k, 0.0, 2.0 * k);
    rq = rq * rq / (4.0 * k + 1e-5);
    return max(rq, br - threshold) / max(br, 1e-5);
}

// しきい値の種類・彩度の偏りで、色 (sRGB の色、α で割った値) の何割を光らせるか (cs_prefilter の flags と p0 を使う)
float3 threshold_contrib(float3 straight, int mode) {
    float mx = max3(straight);
    // 彩度の偏り: 鮮やかな色ほど明るく (負なら白っぽい色ほど明るく) 見なす。±1 で 2 倍 / 1/2
    float sat = (mx > 1e-6) ? (mx - min(straight.r, min(straight.g, straight.b))) / mx : 0.0;
    float bias = exp2(p0.z * (2.0 * sat - 1.0));
    if (mode == 2) {
        // RGB ごと: 成分ごとにしきい値をかける (明るい成分だけが光る → 色が変わる)
        return float3(soft_threshold(straight.r * bias, p0.x, p0.y), soft_threshold(straight.g * bias, p0.x, p0.y),
                      soft_threshold(straight.b * bias, p0.x, p0.y));
    }
    float br = (mode == 1 ? luma_input(straight) : mx) * bias;
    return soft_threshold(br, p0.x, p0.y).xxx;
}

[numthreads(8, 8, 1)]
void cs_prefilter(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (any(q >= dst_size)) return;
    if (!in_rect(id.xy, wr)) return;  // 誰も読まない所 (S16)
    if (!in_act(id.xy)) {
        out1[id.xy] = float4(0.0, 0.0, 0.0, 0.0);  // 元画像の外で、輪郭・画像ベースグローも届かない所 (S16): 光の元は 0
        return;
    }
    int2 p = q - offset;
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    if (all(p >= 0) && all(p < src_size)) {
        c = finite4(tex0.Load(int3(p, 0)));
        out0[uint2(p)] = c;  // 元画像の写し (合成で読む。本体の画像は書き込み先になるので)
    }

    // しきい値は見た目の明るさ (入力の値の色) で比べる
    float3 straight = (c.a > 1e-6) ? max(c.rgb, 0.0) / c.a : float3(0.0, 0.0, 0.0);
    int mode = (flags >> 9) & 3;
    // 乗算済みの値 → 色を α で割ってから計算のリニアにし、α を掛け直す
    float3 light = decode_w(straight) * c.a;
    light *= threshold_contrib(straight, mode);
    int ibg = (flags >> 12) & 3;
    if ((flags & (1 << 14)) != 0) {
        // 輪郭 (S13): 周り (太さの半分と太さの 2 つの輪 × 8 方向) の不透明度の差を光にする。
        // 内側: 自分 − 周りの最小 / 中央: 周りの最大 − 最小 / 外側: 周りの最大 − 自分。色は周りでいちばん不透明な画素の色
        float w = max(edge_p.x, 0.5);
        int pos = (int)edge_p.y;
        float2 ps = float2(p) + 0.5;
        float amin = c.a, amax = c.a;
        float4 cmax = c;
        [unroll] for (int ring = 0; ring < 2; ++ring) {
            float r = (ring == 0) ? 0.5 * w : w;
            float a0 = (ring == 0) ? 0.0 : 0.3926991;  // 外の輪は 22.5° ずらす
            [unroll] for (int k = 0; k < 8; ++k) {
                float th = a0 + 0.7853982 * k;
                float4 sm = finite4(tex0.SampleLevel(lin_border, (ps + r * float2(cos(th), sin(th))) / float2(src_size), 0));
                amin = min(amin, sm.a);
                if (sm.a > cmax.a) cmax = sm;
                amax = max(amax, sm.a);
            }
        }
        float e = saturate((pos == 0) ? c.a - amin : ((pos == 1) ? amax - amin : amax - c.a));
        float3 est = (cmax.a > 1e-6) ? max(cmax.rgb, 0.0) / cmax.a : float3(0.0, 0.0, 0.0);
        float3 elight = decode_w(est) * e * threshold_contrib(est, mode);
        if (ibg == 2) light *= e;  // 乗算: このオブジェクトの光を輪郭の所だけに
        else light = (ibg == 3) ? light + elight : elight;  // 加算 / 置き換え
    } else if (ibg != 0) {
        // 画像ベースグロー: 光の元を別の画像 (画像ファイル / 別のレイヤー) にする・掛ける・足す
        float4 im = finite4(tex2.SampleLevel(lin_border, layer_uv(float2(id.xy), l0_m, l0_c, l0_s), 0));
        float3 ist = (im.a > 1e-6) ? max(im.rgb, 0.0) / im.a : float3(0.0, 0.0, 0.0);
        float3 il = decode_w(ist) * im.a;
        if (ibg == 2) light *= il;  // 乗算: 元の光に画像の色を掛ける
        else {
            float3 ilight = il * threshold_contrib(ist, mode);
            light = (ibg == 1) ? ilight : light + ilight;  // 置き換え / 加算
        }
    }
    float3 contrib = float3(1.0, 1.0, 1.0);
    if ((flags & 64) != 0) {
        // 入力マスク: 他のレイヤーの画像のアルファ / 輝度 (乗算済みなので輝度はアルファも含む)
        float2 uv = layer_uv(float2(id.xy), l1_m, l1_c, l1_s);
        float4 m = tex1.SampleLevel(lin_border, uv, 0);
        float v = saturate(((flags & 128) != 0) ? luma_input(m.rgb) : m.a);
        if ((flags & 256) != 0) v = 1.0 - v;
        contrib *= v;
    }
    contrib *= position_mask(float2(id.xy));  // 位置マスク (光の元に掛けるとき)
    out1[id.xy] = float4(cap3(light * contrib), 0.0);
}

[numthreads(8, 8, 1)]
void cs_down(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    if (!in_act(id.xy)) {
        out0[id.xy] = float4(0.0, 0.0, 0.0, 0.0);  // 読む所が全部 0 (S16)
        return;
    }
    // 書く側の画素 k は読む側の画素 2k + o, 2k + 1 + o にちょうど対応 (その境目が中心)。o = p1.xy (段は中心に揃えてある)
    float2 uv = (float2(id.xy) * 2.0 + 1.0 + p1.xy) / float2(src_size);
    float2 t = 1.0 / float2(src_size);
    if ((flags & 2) == 0) {
        // 品質「低」: 線形補間 4 回 (4x4 の平均)。S11 で 2x2 の平均から変更 (動く光の大きさが揺れにくい)
        float3 s4 = tex0.SampleLevel(lin_border, uv + t * float2(-1.0, -1.0), 0).rgb + tex0.SampleLevel(lin_border, uv + t * float2(1.0, -1.0), 0).rgb +
                    tex0.SampleLevel(lin_border, uv + t * float2(-1.0, 1.0), 0).rgb + tex0.SampleLevel(lin_border, uv + t * float2(1.0, 1.0), 0).rgb;
        out0[id.xy] = float4(s4 * 0.25, 0.0);
        return;
    }
    // 13 タップ (中心・内側 4・外側 8)
    float3 a = tex0.SampleLevel(lin_border, uv + t * float2(-2.0, -2.0), 0).rgb;
    float3 b = tex0.SampleLevel(lin_border, uv + t * float2(0.0, -2.0), 0).rgb;
    float3 c = tex0.SampleLevel(lin_border, uv + t * float2(2.0, -2.0), 0).rgb;
    float3 d = tex0.SampleLevel(lin_border, uv + t * float2(-2.0, 0.0), 0).rgb;
    float3 e = tex0.SampleLevel(lin_border, uv, 0).rgb;
    float3 f = tex0.SampleLevel(lin_border, uv + t * float2(2.0, 0.0), 0).rgb;
    float3 g = tex0.SampleLevel(lin_border, uv + t * float2(-2.0, 2.0), 0).rgb;
    float3 h = tex0.SampleLevel(lin_border, uv + t * float2(0.0, 2.0), 0).rgb;
    float3 i = tex0.SampleLevel(lin_border, uv + t * float2(2.0, 2.0), 0).rgb;
    float3 j = tex0.SampleLevel(lin_border, uv + t * float2(-1.0, -1.0), 0).rgb;
    float3 k = tex0.SampleLevel(lin_border, uv + t * float2(1.0, -1.0), 0).rgb;
    float3 l = tex0.SampleLevel(lin_border, uv + t * float2(-1.0, 1.0), 0).rgb;
    float3 m = tex0.SampleLevel(lin_border, uv + t * float2(1.0, 1.0), 0).rgb;
    float3 s = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    out0[id.xy] = float4(s, 0.0);
}

[numthreads(8, 8, 1)]
void cs_warp(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    if (!in_act(id.xy)) {
        out0[id.xy] = float4(0.0, 0.0, 0.0, 0.0);  // 読む線が全部、光の元が 0 の所 (S16)
        return;
    }
    // 作業空間の画素中心 → キャンバスの位置 (px)
    float2 u = float2(id.xy) + 0.5 - l0_c.zw;
    float2 x = float2(l0_m.x * u.x + l0_m.y * u.y, l0_m.z * u.x + l0_m.w * u.y) + l0_c.xy;
    float3 sum = float3(0.0, 0.0, 0.0);
    float center = (float(taps) - 1.0) * 0.5;
    float per = float(taps) * 0.25;  // なめらかにするとき (1.8.1): 4 画素分を読む。1 画素あたりの回数
    for (int n = 0; n < taps; ++n) {
        float2 xn = x + p1.xy * (float(n) - center);
        float3 c = tex0.SampleLevel(lin_border, xn * l0_s.zw, 0).rgb;
        if ((flags & 16) != 0) c *= soft_threshold(max3(c), p0.x, p0.y);  // 筋だけのしきい値 (リニアの明るさで)
        if ((flags & 32) != 0) c *= twinkle_field(xn);  // 瞬き: 光の点ごとに違う時刻で光る (S11)
        if (p1.z > 0.0) {
            float d = abs(float(n) - center) / per;
            c *= lerp((d < 0.5) ? 4.0 : 0.0, 4.0 * bspline(d), p1.z);  // 箱 → 3 次 B スプライン (平均が 1 になる重み)
        }
        sum += c;
    }
    out0[id.xy] = float4(cap3(sum / float(max(taps, 1))), 0.0);
}

// この段 (tex0、dst_size) を 2 次元のガウスでぼかして読む (S11)。組 (2 画素) は線形補間 1 回で読む。
// 画像の外は 0 (端は暗くなる = 光が外へ逃げる。縦横 2 回に分けていたときと同じ)
// kx, kx1 = 横の重み (bk0, bk1.x と同じ並び)
float3 blur_tex(Texture2D<float4> tx, float2 uv, float2 size, float4 kx, float kx1) {
    float2 t = 1.0 / size;
    float ox[5] = {-kx.w, -kx.y, 0.0, kx.y, kx.w};
    float wx[5] = {kx1, kx.z, kx.x, kx.z, kx1};
    float o[5] = {-bk0.w, -bk0.y, 0.0, bk0.y, bk0.w};
    float w[5] = {bk1.x, bk0.z, bk0.x, bk0.z, bk1.x};
    float3 s = float3(0.0, 0.0, 0.0);
    // 組の数 (bk1.y) での分かれ目は 1 回だけにする (1.8.2。前は 1 画素の読み取りごとに分かれていた)
    [branch] if (bk1.y > 1.5) {  // 品質「高」: 5x5
        [unroll] for (int j = 0; j < 5; ++j) {
            [unroll] for (int i = 0; i < 5; ++i) s += tx.SampleLevel(lin_border, uv + float2(ox[i], o[j]) * t, 0).rgb * (wx[i] * w[j]);
        }
    } else {  // 品質「低」「標準」: 3x3
        [unroll] for (int j3 = 1; j3 < 4; ++j3) {
            [unroll] for (int i3 = 1; i3 < 4; ++i3) s += tx.SampleLevel(lin_border, uv + float2(ox[i3], o[j3]) * t, 0).rgb * (wx[i3] * w[j3]);
        }
    }
    return s;
}
float3 blur_level(float2 uv) {
    bool own_x = (flags & 16) != 0;  // 筋の段 0 をなめらかに作るとき (1.8.1)
    return blur_tex(tex0, uv, float2(dst_size), own_x ? l0_m : bk0, own_x ? l0_c.x : bk1.x);
}

// 1 つ小さい段をテント (1-2-1) で拡大して読む (uv は小さい段の uv)。
// 1.8.2: 線形補間 9 回を、同じ重みになる 4 回にまとめた (画素の値は同じ)。画素の位置 i + f のとき、1 軸あたりの重みは
// 画素 i-1, i, i+1, i+2 に (1-f, 2-f, 1+f, f) / 4。2 画素ずつの組にして、組の中の比は線形補間に任せる
float3 up_tent(Texture2D<float4> tx, float2 uv, float2 size) {
    float2 p = uv * size - 0.5;
    float2 i = floor(p);
    float2 f = p - i;
    float2 g0 = (3.0 - 2.0 * f) * 0.25, g1 = (1.0 + 2.0 * f) * 0.25;
    float2 h0 = (i - 0.5 + (2.0 - f) / (3.0 - 2.0 * f)) / size;  // 画素 i-1, i の組 (画素中心 = 番号 + 0.5)
    float2 h1 = (i + 1.5 + f / (1.0 + 2.0 * f)) / size;          // 画素 i+1, i+2 の組
    return g0.y * (g0.x * tx.SampleLevel(lin_border, float2(h0.x, h0.y), 0).rgb + g1.x * tx.SampleLevel(lin_border, float2(h1.x, h0.y), 0).rgb) +
           g1.y * (g0.x * tx.SampleLevel(lin_border, float2(h0.x, h1.y), 0).rgb + g1.x * tx.SampleLevel(lin_border, float2(h1.x, h1.y), 0).rgb);
}

[numthreads(8, 8, 1)]
void cs_upcombine(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    float3 lv = float3(0.0, 0.0, 0.0);  // この段のぼかし。読む所が全部 0 なら 0 (S16)
    if (!in_act(id.xy)) {
    } else if ((flags & 4) != 0) {
        // 色収差 (ずらし): R を -ずれ、B を +ずれ の位置から読む → R が外へ、B が内へずれて見える。
        // 放射状はキャンバス中心からの距離に比例
        float2 uv = (float2(id.xy) + 0.5) / float2(dst_size);
        float2 d = ((flags & 8) != 0) ? p1.xy : (uv - l1_c.zw) * p1.z;  // l1_c.zw = この段でのキャンバス中心の uv
        lv = float3(blur_level(uv - d).r, blur_level(uv).g, blur_level(uv + d).b);
    } else {
        lv = blur_level((float2(id.xy) + 0.5) / float2(dst_size));
    }
    float3 s = lv * p0.xyz;  // 段の重み (R/G/B の半径倍率・ティントで色ごとに違う)
    // 1 つ小さい段の画素 k は、この段の画素 2k + o, 2k + 1 + o にちょうど対応 (段は中心に揃えてある)。
    // この段の画素中心 → 小さい段の画素の位置 = (id + 0.5) / 2 + l1_c.xy
    float2 uv_small = ((float2(id.xy) + 0.5) * 0.5 + l1_c.xy) / float2(src_size);
    if ((flags & 1) != 0 && (flags & 2) == 0) {
        // 品質「低」: 1 つ小さい段を線形補間 1 回で拡大して足す
        s += tex1.SampleLevel(lin_border, uv_small, 0).rgb;
    } else if ((flags & 1) != 0) {
        // 1 つ小さい段をテント (1-2-1) で拡大して足す
        s += up_tent(tex1, uv_small, float2(src_size));
    }
    out0[id.xy] = float4(cap3(s), 0.0);
}

// AgX (1.9.0): 明るい色ほど、色相を保ったまま自然に白へ抜ける。行列と曲線の近似は Benjamin Wrensch の
// 「Minimal AgX Implementation」(MIT License。third_party/agx/LICENSE.txt) の値。入力の原色のリニアで計算する
float3 agx(float3 x) {
    float3 c = max(from_work(x), 0.0);
    c = float3(dot(float3(0.842479062253094, 0.0784335999999992, 0.0792237451477643), c),
               dot(float3(0.0423282422610123, 0.878468636469772, 0.0791661274605434), c),
               dot(float3(0.0423756549057051, 0.0784336, 0.879142973793104), c));
    c = saturate((log2(max(c, 1e-10)) + 12.47393) / 16.5);  // -12.47393 〜 4.026069 段を 0〜1 に
    float3 c2 = c * c, c4 = c2 * c2;
    c = 15.5 * c4 * c2 - 40.14 * c4 * c + 31.96 * c4 - 6.868 * c2 * c + 0.4298 * c2 + 0.1191 * c - 0.00232;
    c = float3(dot(float3(1.19687900512017, -0.0980208811401368, -0.0990297440797205), c),
               dot(float3(-0.0528968517574562, 1.15190312990417, -0.0989611768448433), c),
               dot(float3(-0.0529716355144438, -0.0980434501171241, 1.15107367264116), c));
    return to_work(pow(max(c, 0.0), 2.2));  // 表示の値 → リニア
}

// John Hable の曲線 (Uncharted 2)
float3 hable(float3 x) { return (x * (0.15 * x + 0.05) + 0.004) / (x * (0.15 * x + 0.5) + 0.06) - 0.02 / 0.3; }

// トーンマッピング (リニアの光)。1 = ソフト: 0.8 までそのまま、上を 1 へなめらかに丸める
// 2 = フィルミック (ACES の近似)、3 = シネマ: 明るさで丸めて、とても明るい所ほど白に抜ける
// 1.9.0: 4 = ラインハルト、5 = ラインハルト 2 (4.0 が白になる)、6 = ハブル (白 11.2)、7 = AgX、
//        8 = 彩度を抑える: 明るい所ほど色を抜く (明るさは変えない。どれだけ抜くかは強さ)
float3 tonemap(float3 x, int mode) {
    x = max(x, 0.0);
    if (mode == 1) {
        const float k = 0.8;
        return (x <= k) ? x : k + (1.0 - k) * (1.0 - exp(-(x - k) / (1.0 - k)));
    }
    if (mode == 2) return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
    if (mode == 4) return x / (1.0 + x);
    if (mode == 5) return saturate(x * (1.0 + x / 16.0) / (1.0 + x));
    if (mode == 6) return saturate(hable(2.0 * x) / hable(11.2).x);
    if (mode == 7) return agx(x);
    float l = luma_work(x);
    if (mode == 8) return lerp(x, l.xxx, saturate(l) * out_p.y);
    if (l <= 1e-6) return x;
    const float kc = 0.6;
    float lt = (l <= kc) ? l : kc + (1.0 - kc) * (1.0 - exp(-(l - kc) / (1.0 - kc)));
    float3 c = x * (lt / l);
    return lerp(c, lt.xxx, saturate((l - 0.8) / 2.0));
}

// 計算のリニアの光を、トーンマッピングして入力の値にする。強さ (1.9.0) は、かける前 (1 で切った値) と後を表示の値で混ぜる
float3 tone_encode(float3 x, int mode) {
    float3 t = encode_w(tonemap(x, mode));
    if (mode != 8 && out_p.y < 1.0) t = lerp(min(encode_w(x), 1.0), t, out_p.y);
    return t;
}

// ソフトライト (1.9.0): 光 g に色 c を重ねる (どちらも入力の値。core の softlight_value と同じ)。1 を超える分はそのまま足す
float3 soft_light(float3 g, float3 c) {
    float3 m = min(g, 1.0);
    float3 d = (m <= 0.25) ? ((16.0 * m - 12.0) * m + 4.0) * m : sqrt(m);
    float3 r = (c <= 0.5) ? m - (1.0 - 2.0 * c) * m * (1.0 - m) : m + (2.0 * c - 1.0) * (d - m);
    return r + (g - m);
}

// 自動生成のレンズダート (0〜1)。3 つの大きさの、ぼやけた丸い汚れ (ほこり・水滴の跡) と薄いむら。
// x: キャンバス中心からの位置 (px)、size: いちばん大きい粒の間隔 (px)、seed: 模様の種
float procedural_dirt(float2 x, float size, float seed, bool twinkle) {
    float v = 0.0;
    float cell = max(size, 4.0);
    for (int k = 0; k < 3; ++k) {
        float2 g = floor(x / cell);
        float2 f = x / cell - g;
        float2 key = g + float2(seed * 17.13 + k * 101.7, seed * 3.71 - k * 57.3);
        if (hash12(key) < 0.45) {
            float2 center = 0.2 + 0.6 * float2(hash12(key + 11.1), hash12(key + 23.7));
            float r = lerp(0.12, 0.3, hash12(key + 5.3));
            float soft = lerp(0.3, 0.9, hash12(key + 7.9));
            float dist = length(f - center);
            float blob = lerp(0.25, 1.0, hash12(key + 3.1)) * (1.0 - smoothstep(r * (1.0 - soft), r, dist));
            // 瞬き (S11): 円 1 つずつ、違う時刻で光る
            if (twinkle) blob *= twinkle_gain(twinkle_node(key + tw_a.w * float2(5.3, 9.1), tw_b.x, tw_a.y));
            v += blob;
        }
        cell *= 0.5;
    }
    // 薄いむら (大きな周期のなめらかなノイズ)
    float2 q = x / (size * 3.0) + seed;
    float2 qi = floor(q), qf = frac(q);
    float2 w = qf * qf * (3.0 - 2.0 * qf);
    float n = lerp(lerp(hash12(qi), hash12(qi + float2(1, 0)), w.x), lerp(hash12(qi + float2(0, 1)), hash12(qi + 1.0), w.x), w.y);
    return saturate(v * 0.8 + n * 0.25);
}

// 光芒 (S13): 中心へ向かって読む放射状のぼかし 1 回分。出力の画素 = キャンバスの点 x で、
// 中心 c と x を結ぶ線上の c + (x - c)·e^{-step·k} (k = 0..taps-1) を重み e^{-decay·k} で平均する。
// 中心に近い所の光が外へ運ばれる = 光が外へ伸びる。3 回重ねると taps^3 通りの位置を読んだのと同じ
[numthreads(8, 8, 1)]
void cs_shine(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    float2 x = (float2(id.xy) + 0.5) / float2(dst_size) * shine_b.xy;  // キャンバスの px (光芒の画像の左上から測る。1.8.2)
    float2 c = shine_a.xy;
    float3 sum = float3(0.0, 0.0, 0.0);
    float ws = 0.0;
    for (int k = 0; k < taps; ++k) {
        float m = exp(-shine_a.z * k);
        float w = exp(-shine_a.w * k);
        float3 v = tex0.SampleLevel(lin_border, (c + (x - c) * m + p1.xy) * shine_b.zw, 0).rgb;
        if ((flags & 16) != 0) v *= soft_threshold(max3(v), p0.x, p0.y);
        sum += v * w;
        ws += w;
    }
    out0[id.xy] = float4(sum / max(ws, 1e-6), 0.0);
}

// 光芒のムラ (S13): 中心のまわりの角度ごとの明るさ (0〜1)。角度で一周するとつながり、時刻でゆっくり変わる
float shine_mura(float2 xy) {
    float2 d = xy + 0.5 - shine_c.xy;
    float a = (atan2(d.y, d.x) / 6.2831853 + 0.5) * shine_c.w;  // 0〜本数
    float n = 0.0, amp = 1.0, tot = 0.0;
    [unroll] for (int o = 0; o < 2; ++o) {
        float k = shine_c.w * (o == 0 ? 1.0 : 3.0);
        float ao = a * (o == 0 ? 1.0 : 3.0);
        float i = floor(ao);
        float f = smoothstep(0.0, 1.0, ao - i);
        float i0 = i - k * floor(i / k), i1 = (i + 1.0) - k * floor((i + 1.0) / k);  // 一周でつなぐ
        float t = shine_d.x + o * 17.0;
        float j = floor(t);
        float g = smoothstep(0.0, 1.0, t - j);
        float2 sd = float2(shine_d.y * 3.7 + o * 31.0, 0.0);
        float v0 = lerp(hash12(float2(i0, j) + sd), hash12(float2(i1, j) + sd), f);
        float v1 = lerp(hash12(float2(i0, j + 1.0) + sd), hash12(float2(i1, j + 1.0) + sd), f);
        n += lerp(v0, v1, g) * amp;
        tot += amp;
        amp *= 0.5;
    }
    return n / tot;
}

// レンズダートの画像 (計算のリニア。乗算済みのまま = 透明な所は 0 = 汚れなし)。画像ファイル・別のレイヤー
float3 dirt_image(float2 xy) {
    float2 uv = layer_uv(xy, dirt_m, dirt_c, dirt_s);
    if (dirt_q.z > 0.5) {
        // 端を繰り返す (1.9.0): 鏡のように折り返す。画像の外の 0 と混ざらないよう、端は半画素内側まで
        uv = 1.0 - abs(frac(uv * 0.5) * 2.0 - 1.0);
        uv = clamp(uv, 0.5 * dirt_s.xy, 1.0 - 0.5 * dirt_s.xy);
    }
    float3 d = decode_w(tex4.SampleLevel(lin_border, uv, 0).rgb);
    if ((flags & (1 << 24)) != 0) d *= twinkle_field(xy);  // 画像は場所ごとに瞬く
    return d;
}
float3 dirt_pattern(float2 xy) {
    float3 d;
    if ((flags & (1 << 23)) != 0) d = procedural_dirt(xy + 0.5 - dirt_c.xy, dirt_p.z, dirt_p.y, (flags & (1 << 24)) != 0).xxx;
    else d = dirt_image(xy);
    return d;
}

// レンズダートが出る範囲 = 広い光 (外側の段)。u0 = 段 0 の px
float3 dirt_matte(float2 u0) {
    float2 wuv = u0 * p1.xy + p1.zw;  // 広い光の段の uv
    float3 wide = (((flags & (1 << 14)) != 0) ? sample_bspline(tex5, wuv, tex_sz.zw) : tex5.SampleLevel(lin_border, wuv, 0).rgb) * p0.z;
    // 1.9.0: 光の色に染める 100% (初期値) = 光の色ごと、0% = 光の明るさだけ (汚れの画像の色がそのまま出る)
    if (out_p.z < 1.0) wide = lerp(luma_work(wide).xxx, wide, out_p.z);
    if (dirt_q.w > 0.5) wide = cap3(pow(max(wide * dirt_q.x, 0.0), dirt_q.y));
    return wide;
}

// 光条の線 i を、その作業空間から読む (S11: 足し合わせのパスを使わず、合成で直接読む)
float3 ray_line(Texture2D<float4> t, int i, float2 xy) {
    float2 u0 = layer_uv(xy, ray_m[i], ray_c[i], float4(1.0, 1.0, 0.0, 0.0));
    return t.SampleLevel(lin_border, u0 * ray_s[i].xy + ray_s[i].zw, 0).rgb;
}

[numthreads(8, 8, 1)]
void cs_composite(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    int2 bp = int2(id.xy) - offset;  // 元画像の写し (base) は余白なしの大きさ。余白では 0 (1.8.2)
    float4 base = (all(bp >= 0) && all(bp < src_size)) ? tex0.Load(int3(bp, 0)) : float4(0.0, 0.0, 0.0, 0.0);
    float4 o;
    if ((flags & (1 << 17)) != 0) {
        // 表示 = グローの入力: しきい値・マスクをかけた光の元 (キャンバスの段 0、リニア) を見る
        float3 c0 = max(tex3.Load(int3(id.xy, 0)).rgb, 0.0);
        float3 ei = encode_w(c0);
        out0[id.xy] = float4(ei, saturate(max3(ei)));
        return;
    }
    // グローは層の作業空間 (縦横比・角度・ダウンサンプリング) から読む。変換なしなら画素中心をそのまま読む
    // 段の uv = 段 0 の px × l0_s.xy + l0_s.zw (段は作業空間の中心に揃えてある)
    float2 u0 = layer_uv(float2(id.xy), l0_m, l0_c, float4(1.0, 1.0, 0.0, 0.0));
    int show = (int)out_p.w;  // 確認用の表示 (1.9.0)
    if (show == 4 || show == 5) {
        // レンズダートの画像 (プラグインが受け取った汚れそのもの) / 範囲 (汚れに掛ける光)。黒の上に見せる
        float3 v = float3(0.0, 0.0, 0.0);
        if (show == 4) v = dirt_pattern(float2(id.xy));
        else if ((flags & (1 << 22)) != 0) v = dirt_matte(u0);
        out0[id.xy] = float4(cap3(encode_w(v)), 1.0);
        return;
    }
    float2 uv = u0 * l0_s.xy + l0_s.zw;
    float3 glow;
    if ((flags & (1 << 10)) != 0) {
        // 段 0 をここで作る (S14): cs_upcombine の段 0 と同じ計算。段 0 の画素 = キャンバスの画素 (左上に揃えて置いてある)
        float2 xy = float2(id.xy) + 0.5;
        float3 b0 = in_act(id.xy) ? blur_tex(tex13, xy / fuse_a.xy, fuse_a.xy, bk0, bk1.x) : float3(0.0, 0.0, 0.0);  // S16
        glow = b0 * fuse_w.rgb;
        float2 uv1 = (xy * 0.5 + fuse_a.zw) / fuse_b.xy;
        glow += (fuse_b.z > 0.5) ? up_tent(tex1, uv1, fuse_b.xy) : tex1.SampleLevel(lin_border, uv1, 0).rgb;
    } else if ((flags & 4) != 0) glow = tex1.SampleLevel(point_border, uv, 0).rgb;
    else if ((flags & (1 << 13)) != 0) glow = sample_bspline(tex1, uv, tex_sz.xy);  // 縮めた段から: なめらかに拡大
    else glow = tex1.SampleLevel(lin_border, uv, 0).rgb;
    glow *= p0.z;
    int tint_mode = (flags >> 11) & 3;
    if (tint_mode != 0) {
        float3 t;
        if (tint_mode == 1) {
            // オーバーレイ: 光を sRGB にしてティント色と重ね、リニアに戻す (色が鮮やかになる)
            float3 g = encode_w(glow);
            float3 c = encode_w(tint.rgb);
            t = decode_w((g < 0.5) ? 2.0 * g * c : 1.0 - 2.0 * (1.0 - g) * (1.0 - c));
        } else if (tint_mode == 3) {
            t = decode_w(soft_light(encode_w(glow), saturate(encode_w(tint.rgb))));  // ソフトライト (1.9.0)
        } else {
            // カラー化: 光の明るさ (輝度) はそのままで、色をティント色にする
            t = tint.rgb * (luma_work(glow) / max(luma_work(tint.rgb), 1e-5));
        }
        glow = lerp(glow, t, saturate(tint.a));
    }
    if ((flags & 8) != 0) {
        float2 uv1 = layer_uv(float2(id.xy), l1_m, l1_c, float4(1.0, 1.0, 0.0, 0.0)) * l1_s.xy + l1_s.zw;
        float3 st = (streak_color.a > 0.0) ? sample_streak(tex2, uv1, p0.y, streak_color.a) : tex2.SampleLevel(lin_border, uv1, 0).rgb;
        glow += st * streak_color.rgb;
    }
    int nr = (flags >> 6) & 7;  // 光条の線の数
    if (nr > 0) {
        float2 xy = float2(id.xy);
        float3 r = ray_line(tex6, 0, xy);
        if (nr > 1) r += ray_line(tex7, 1, xy);
        if (nr > 2) r += ray_line(tex8, 2, xy);
        if (nr > 3) r += ray_line(tex9, 3, xy);
        if (nr > 4) r += ray_line(tex10, 4, xy);
        if (nr > 5) r += ray_line(tex11, 5, xy);
        glow += max(r, 0.0) * rays_color.rgb;
    }
    if ((flags & (1 << 9)) != 0) {
        // 光芒 (S13): 縮めた画像を 3 次 B スプラインで拡大し、角度ごとのムラを掛ける
        float3 sh = sample_bspline(tex12, (float2(id.xy) + 0.5 - shine_b.xy) / shine_b.zw, shine_d.zw);
        float n = shine_mura(float2(id.xy));
        float f = lerp(1.0, 3.0 * n * n, saturate(shine_c.z));
        glow += max(sh, 0.0) * f * shine_color.rgb;
    }
    if (show == 6) glow = float3(0.0, 0.0, 0.0);  // レンズダートの光だけを見る (1.9.0)
    if ((flags & (1 << 22)) != 0) {
        // レンズダート: 広い光 (外側の段) にダートの模様を掛けて足す。光が届いた所だけにレンズの汚れが浮かぶ
        glow += dirt_matte(u0) * dirt_pattern(float2(id.xy)) * dirt_p.x;
    }
    // 位置マスク (出た光に掛けるとき) と光の出る範囲 (S10)
    glow *= position_mask(float2(id.xy));
    int range = (flags >> 28) & 3;
    if (range == 1) glow *= 1.0 - saturate(base.a);  // 外側だけ: 元画像の形の外 (文字の中は元の色のまま)
    else if (range == 2) glow *= saturate(base.a);   // 内側だけ: 元画像の形の中に光をこもらせる
    // 出力 (S6): 合成モード・元画像の不透明度・トーンマッピング・アンマルチ・ディザ
    bool glow_only = (flags & 1) != 0;
    int blend = (flags >> 15) & 3;  // 0 = 加算, 1 = スクリーン, 2 = 比較(明)
    int tm = (int)out_p.x;          // トーンマッピング (0 = なし。種類は tonemap の説明)
    float4 b = base * p0.x;         // 元画像の不透明度 (乗算済みなので全体に掛ける)
    if ((flags & (1 << 30)) != 0) {
        // 元画像もちらつかせる: 色をリニアで p0.w 倍 (ネオン管そのものが暗くなる)。不透明度は変えない
        b.rgb = enc(dec(b.rgb) * p0.w);
    }
    // 加算: 計算のリニアで足し、光が無い所は元画像とまったく同じになるよう「増えた分」だけを足す。
    // トーンマッピングは元画像 + 光 にかけて、増えた分 (光の肩の丸まり方) だけに効かせる。
    // 元画像は「黒の上に重ねた見た目」(乗算済みの値そのもの) をリニアにする。色を α で割ってから
    // リニアにすると、文字の縁 (半透明) だけ足し方が足りず、内側と外側より暗い筋になる (S6 の実機で発見)
    bool add = !glow_only && blend == 0;
    float3 sl = float3(0.0, 0.0, 0.0), g0 = float3(0.0, 0.0, 0.0), g;
    if (add) sl = decode_w(b.rgb);
    float3 lit = add ? sl + glow : glow;
    [branch] if (tm != 0) {
        g = tone_encode(lit, tm);
        [branch] if (add) g0 = tone_encode(sl, tm);
    } else {
        g = encode_w(lit);
        [branch] if (add) g0 = encode_w(sl);
    }
    float3 e;
    if (glow_only) e = g;               // グローのみ: 光を入力の色空間の値にする (黒の上に置くと光そのものになる)
    else if (add) e = b.rgb + (g - g0);
    else if (blend == 1) e = b.rgb + saturate(g) * (1.0 - saturate(b.rgb));  // スクリーン (1.0 で頭打ち)。表示の値で重ねる
    else e = max(b.rgb, g);             // 比較(明)
    if ((flags & (1 << 21)) != 0) {
        // ディザ: 光で増えた所だけに ±1/255 の三角分布のノイズ (8bit に書き出したときの縞を防ぐ)
        float inc = saturate((max3(e) - max3(glow_only ? float3(0.0, 0.0, 0.0) : b.rgb)) * 255.0);
        e += (hash12(float2(id.xy)) - hash12(float2(id.xy) + 37.7)) * (inc / 255.0);
    }
    // アンマルチ (既定): 光の明るさから不透明度を作る (透明な所にも光が見える)。
    // オフ: 不透明度は元画像のまま (乗算済みで色 > 不透明度になる所は、背景に光が足される)
    float a;
    if ((flags & (1 << 18)) == 0) a = glow_only ? saturate(max3(e)) : max(b.a, saturate(max3(e)));
    else a = glow_only ? 0.0 : b.a;
    o = float4(cap3(e), a);
    out0[id.xy] = o;
}
