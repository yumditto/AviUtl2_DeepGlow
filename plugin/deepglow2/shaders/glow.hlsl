// S2: コアのグロー (すべてコンピュートシェーダ、8x8 スレッド)
//
//   cs_prefilter : 本体の画像 → base (余白を付けた大きさに置き直した元画像。本体と同じ sRGB の乗算済みα)
//                              + 段 0 (リニアに直し、しきい値・彩度の偏り・入力マスクで光る部分を取り出したもの)
//   cs_down      : 段 i → 段 i+1 (1/2 に縮小。品質で 13 タップ / 線形補間 1 回)
//   cs_warp      : キャンバスの段 0 → 光の層の作業空間 (縦横比・角度で軸ごとに縮めて回した空間。
//                  1 画素が覆う長さぶん読んで平均。変換なしの層は余白を付けて写すだけ)
//   cs_blur      : 段の中で縦・横に分けたガウス
//   cs_upcombine : 小さい段から順に「その段 × 重み + 1 つ小さい段を拡大したもの」を足し上げる。
//                  色収差 (ずらし) はここで、段の R / B を読む位置をずらす (芯の段は 0、外側の段ほど大きく)
//   cs_composite : base + グロー + 筋 (それぞれの作業空間から読む) → 書き込み先 (sRGB に戻す)

//
// 本体の画像は sRGB の値のまま (S1 の実機確認で 808080 → 0.502)。光はリニアで足す。
// 画素は乗算済みα。読む側は SRV、書く側は UAV (型付き UAV の読み込みは使わない)
Texture2D<float4> tex0 : register(t0);
Texture2D<float4> tex1 : register(t1);  // cs_prefilter: 入力マスク
Texture2D<float4> tex2 : register(t2);  // cs_composite: 筋の層 / cs_prefilter: 画像ベースグローの画像
Texture2D<float4> tex3 : register(t3);  // cs_composite: グローの入力 (表示 = グローの入力のとき)
Texture2D<float4> tex4 : register(t4);  // cs_composite: レンズダートの画像
Texture2D<float4> tex5 : register(t5);  // cs_composite: 広い光 (レンズダート用。外側の段だけを足し上げたもの)
RWTexture2D<float4> out0 : register(u0);
RWTexture2D<float4> out1 : register(u1);
SamplerState lin_border : register(s0);    // 線形補間、範囲外は 0 (透明)
SamplerState point_border : register(s1);  // 補間なし、範囲外は 0 (ダウンサンプリングの「ブロック」)

cbuffer GlowParams : register(b0) {
    int2 src_size;  // 読む画像の大きさ
    int2 dst_size;  // 書く画像の大きさ
    int2 offset;    // cs_prefilter: 書く画像で元画像を置く位置 (= 余白)
    int flags;      // cs_down: 2 = 13 タップ / cs_upcombine: 1 = 小さい段を足す, 2 = テント, 4 = 色収差 (ずらし),
                    //                                            8 = 色収差は平行 (無ければ放射状)
                    // cs_composite: 1 = グローのみ, 4 = 補間なしで拡大, 8 = 筋を足す,
                    //               ティント (flags >> 11) & 3: 0 = なし, 1 = オーバーレイ, 2 = カラー化
                    //               合成モード (flags >> 15) & 3: 0 = 加算, 1 = スクリーン, 2 = 比較(明)
                    //               1 << 17 = グローの入力を表示, 1 << 18 = アンマルチしない,
                    //               トーンマッピング (flags >> 19) & 3, 1 << 21 = ディザ,
                    //               1 << 22 = レンズダート, 1 << 23 = レンズダートは自動生成
                    // cs_warp: 16 = 追加のしきい値
                    // cs_prefilter / cs_composite: 32 = ガンマ補正オフ (sRGB の値のまま計算)
                    // cs_prefilter: 64 = 入力マスク, 128 = マスクは輝度 (無ければアルファ), 256 = マスクを反転,
                    //               しきい値の種類 (flags >> 9) & 3: 0 = 最大成分, 1 = 輝度, 2 = RGB ごと
                    //               画像ベースグロー (flags >> 12) & 3: 0 = なし, 1 = 置き換え, 2 = 乗算, 3 = 加算
    int taps;       // cs_blur: 片側のタップ数 / cs_warp: 読む回数
    float4 p0;      // cs_prefilter: (しきい値, しきい値の幅, 彩度の偏り, -) / cs_upcombine: (重み R, G, B, -)
                    // cs_composite: (元画像の不透明度, -, 強さ, -)
                    // cs_warp: (追加のしきい値 [リニア], しきい値の幅, -, -)
    float4 p1;      // cs_blur: (向き x, 向き y, σ, -) / cs_warp: (読む間隔 x, y [キャンバス px], -, -)
                    // cs_upcombine: 色収差 (平行のずれ u, v [uv], 放射状の率, -)。どれもこの段の分 (段の位置を掛けたもの)
    // 光の層の変換 (L0 = 丸いグロー or cs_warp の対象の層, L1 = 筋 / cs_prefilter では L1 = 入力マスク、L0 = 画像ベースグローの置き方)
    float4 l0_m;    // cs_warp: B (作業空間 → キャンバス) / cs_composite: A (キャンバス → 作業空間)。(m00, m01, m10, m11)
    float4 l0_c;    // (キャンバスの中心 x, y, 作業空間での中心の位置 x, y)
    float4 l0_s;    // (1 / 作業空間の幅, 1 / 高さ, 1 / キャンバスの幅, 1 / 高さ)
    float4 l1_m;
    float4 l1_c;
    float4 l1_s;
    float4 streak_color;  // cs_composite: 筋の色 (リニア) × 強さ
    float4 tint;          // cs_composite: オーバーレイ・カラー化の色 (リニア) と強さ (a)
    // レンズダート (cs_composite): 画像の置き方 (layer_uv と同じ形) と (強さ, シード, 自動生成の粒の大きさ [px], -)
    float4 dirt_m;
    float4 dirt_c;
    float4 dirt_s;
    float4 dirt_p;
};

// キャンバスの画素中心 → 層の作業空間の uv
float2 layer_uv(float2 xy, float4 m, float4 c, float4 sz) {
    float2 x = xy + 0.5 - c.xy;
    float2 u = float2(m.x * x.x + m.y * x.y, m.z * x.x + m.w * x.y) + c.zw;
    return u * sz.xy;
}

float max3(float3 c) { return max(c.r, max(c.g, c.b)); }

// sRGB ⇔ リニア。1 を超える値 (HDR) も同じ式を延ばして扱う。負の値は 0
float3 srgb_to_linear(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.04045) ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 linear_to_srgb(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.0031308) ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// 乗算済み sRGB → 乗算済みリニア (色を α で割ってからリニアにし、α を掛け直す)
float3 premul_srgb_to_linear(float4 p) {
    if (p.a <= 1e-6) return float3(0.0, 0.0, 0.0);
    return srgb_to_linear(p.rgb / p.a) * p.a;
}

float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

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
    float br = (mode == 1 ? luma(straight) : mx) * bias;
    return soft_threshold(br, p0.x, p0.y).xxx;
}

[numthreads(8, 8, 1)]
void cs_prefilter(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (any(q >= dst_size)) return;
    int2 p = q - offset;
    float4 c = float4(0.0, 0.0, 0.0, 0.0);
    if (all(p >= 0) && all(p < src_size)) c = tex0.Load(int3(p, 0));
    out0[id.xy] = c;

    bool gamma_off = (flags & 32) != 0;
    // しきい値は見た目の明るさ (sRGB の色) で比べる
    float3 straight = (c.a > 1e-6) ? max(c.rgb, 0.0) / c.a : float3(0.0, 0.0, 0.0);
    int mode = (flags >> 9) & 3;
    float3 light = gamma_off ? max(c.rgb, 0.0) : premul_srgb_to_linear(c);
    light *= threshold_contrib(straight, mode);
    int ibg = (flags >> 12) & 3;
    if (ibg != 0) {
        // 画像ベースグロー: 光の元を別の画像 (画像ファイル / 別のレイヤー) にする・掛ける・足す
        float4 im = tex2.SampleLevel(lin_border, layer_uv(float2(id.xy), l0_m, l0_c, l0_s), 0);
        float3 ist = (im.a > 1e-6) ? max(im.rgb, 0.0) / im.a : float3(0.0, 0.0, 0.0);
        float3 il = gamma_off ? ist * im.a : srgb_to_linear(ist) * im.a;
        if (ibg == 2) light *= gamma_off ? ist * im.a : srgb_to_linear(ist) * im.a;  // 乗算: 元の光に画像の色を掛ける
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
        float v = saturate(((flags & 128) != 0) ? luma(m.rgb) : m.a);
        if ((flags & 256) != 0) v = 1.0 - v;
        contrib *= v;
    }
    out1[id.xy] = float4(light * contrib, 0.0);
}

[numthreads(8, 8, 1)]
void cs_down(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    // 書く側の画素中心に対応する読む側の uv (奇数の大きさでもずれない)
    float2 uv = (float2(id.xy) + 0.5) / float2(dst_size);
    if ((flags & 2) == 0) {
        // 品質「低」: 線形補間 1 回 (2x2 の平均)
        out0[id.xy] = float4(tex0.SampleLevel(lin_border, uv, 0).rgb, 0.0);
        return;
    }
    // 13 タップ (中心・内側 4・外側 8)
    float2 t = 1.0 / float2(src_size);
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
    // 作業空間の画素中心 → キャンバスの位置 (px)
    float2 u = float2(id.xy) + 0.5 - l0_c.zw;
    float2 x = float2(l0_m.x * u.x + l0_m.y * u.y, l0_m.z * u.x + l0_m.w * u.y) + l0_c.xy;
    float3 sum = float3(0.0, 0.0, 0.0);
    float center = (float(taps) - 1.0) * 0.5;
    for (int n = 0; n < taps; ++n) {
        float2 xn = x + p1.xy * (float(n) - center);
        float3 c = tex0.SampleLevel(lin_border, xn * l0_s.zw, 0).rgb;
        if ((flags & 16) != 0) c *= soft_threshold(max3(c), p0.x, p0.y);  // 筋だけのしきい値 (リニアの明るさで)
        sum += c;
    }
    out0[id.xy] = float4(sum / float(max(taps, 1)), 0.0);
}

[numthreads(8, 8, 1)]
void cs_blur(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (any(q >= dst_size)) return;
    int2 dir = int2(p1.xy);
    float inv2s2 = 1.0 / (2.0 * p1.z * p1.z);
    float3 sum = float3(0.0, 0.0, 0.0);
    float wsum = 0.0;
    for (int n = -taps; n <= taps; ++n) {
        float w = exp(-float(n * n) * inv2s2);
        wsum += w;  // 画像の外 (透明) も数に入れて割る → 端は暗くなる (光が外へ逃げる)
        int2 p = q + dir * n;
        if (all(p >= 0) && all(p < dst_size)) sum += tex0.Load(int3(p, 0)).rgb * w;
    }
    out0[id.xy] = float4(sum / wsum, 0.0);
}

[numthreads(8, 8, 1)]
void cs_upcombine(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    float3 lv;
    if ((flags & 4) != 0) {
        // 色収差 (ずらし): R を -ずれ、B を +ずれ の位置から読む → R が外へ、B が内へずれて見える。
        // 放射状は作業空間での中心 (l0_c.zw / 作業空間の大きさ) からの距離に比例
        float2 uv = (float2(id.xy) + 0.5) / float2(dst_size);
        float2 d = ((flags & 8) != 0) ? p1.xy : (uv - l0_c.zw * l0_s.xy) * p1.z;
        lv = float3(tex0.SampleLevel(lin_border, uv - d, 0).r, tex0.Load(int3(id.xy, 0)).g,
                    tex0.SampleLevel(lin_border, uv + d, 0).b);
    } else {
        lv = tex0.Load(int3(id.xy, 0)).rgb;
    }
    float3 s = lv * p0.xyz;  // 段の重み (R/G/B の半径倍率・ティントで色ごとに違う)
    if ((flags & 1) != 0 && (flags & 2) == 0) {
        // 品質「低」: 1 つ小さい段を線形補間 1 回で拡大して足す
        float2 uv = (float2(id.xy) + 0.5) / float2(dst_size);
        s += tex1.SampleLevel(lin_border, uv, 0).rgb;
    } else if ((flags & 1) != 0) {
        // 1 つ小さい段をテント (1-2-1) で拡大して足す
        float2 uv = (float2(id.xy) + 0.5) / float2(dst_size);
        float2 t = 1.0 / float2(src_size);
        float3 u = tex1.SampleLevel(lin_border, uv + t * float2(-1.0, -1.0), 0).rgb;
        u += tex1.SampleLevel(lin_border, uv + t * float2(0.0, -1.0), 0).rgb * 2.0;
        u += tex1.SampleLevel(lin_border, uv + t * float2(1.0, -1.0), 0).rgb;
        u += tex1.SampleLevel(lin_border, uv + t * float2(-1.0, 0.0), 0).rgb * 2.0;
        u += tex1.SampleLevel(lin_border, uv, 0).rgb * 4.0;
        u += tex1.SampleLevel(lin_border, uv + t * float2(1.0, 0.0), 0).rgb * 2.0;
        u += tex1.SampleLevel(lin_border, uv + t * float2(-1.0, 1.0), 0).rgb;
        u += tex1.SampleLevel(lin_border, uv + t * float2(0.0, 1.0), 0).rgb * 2.0;
        u += tex1.SampleLevel(lin_border, uv + t * float2(1.0, 1.0), 0).rgb;
        s += u / 16.0;
    }
    out0[id.xy] = float4(s, 0.0);
}

// トーンマッピング (リニアの光)。1 = ソフト: 0.8 までそのまま、上を 1 へなめらかに丸める
// 2 = フィルミック (ACES の近似)、3 = シネマ: 明るさで丸めて、とても明るい所ほど白に抜ける
float3 tonemap(float3 x, int mode) {
    x = max(x, 0.0);
    if (mode == 1) {
        const float k = 0.8;
        return (x <= k) ? x : k + (1.0 - k) * (1.0 - exp(-(x - k) / (1.0 - k)));
    }
    if (mode == 2) return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
    float l = luma(x);
    if (l <= 1e-6) return x;
    const float kc = 0.6;
    float lt = (l <= kc) ? l : kc + (1.0 - kc) * (1.0 - exp(-(l - kc) / (1.0 - kc)));
    float3 c = x * (lt / l);
    return lerp(c, lt.xxx, saturate((l - 0.8) / 2.0));
}

// 画素位置から 0〜1 の疑似乱数 (ディザ・レンズダート用)
float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

// 自動生成のレンズダート (0〜1)。3 つの大きさの、ぼやけた丸い汚れ (ほこり・水滴の跡) と薄いむら。
// x: キャンバス中心からの位置 (px)、size: いちばん大きい粒の間隔 (px)、seed: 模様の種
float procedural_dirt(float2 x, float size, float seed) {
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
            v += lerp(0.25, 1.0, hash12(key + 3.1)) * (1.0 - smoothstep(r * (1.0 - soft), r, dist));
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

[numthreads(8, 8, 1)]
void cs_composite(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= dst_size)) return;
    float4 base = tex0.Load(int3(id.xy, 0));
    float4 o;
    if ((flags & (1 << 17)) != 0) {
        // 表示 = グローの入力: しきい値・マスクをかけた光の元 (キャンバスの段 0、リニア) を見る
        float3 c0 = max(tex3.Load(int3(id.xy, 0)).rgb, 0.0);
        float3 ei = ((flags & 32) != 0) ? c0 : linear_to_srgb(c0);
        out0[id.xy] = float4(ei, saturate(max3(ei)));
        return;
    }
    // グローは層の作業空間 (縦横比・角度・ダウンサンプリング) から読む。変換なしなら画素中心をそのまま読む
    float2 uv = layer_uv(float2(id.xy), l0_m, l0_c, l0_s);
    float3 glow = ((flags & 4) != 0) ? tex1.SampleLevel(point_border, uv, 0).rgb : tex1.SampleLevel(lin_border, uv, 0).rgb;
    glow *= p0.z;
    int tint_mode = (flags >> 11) & 3;
    if (tint_mode != 0) {
        float3 t;
        if (tint_mode == 1) {
            // オーバーレイ: 光を sRGB にしてティント色と重ね、リニアに戻す (色が鮮やかになる)
            float3 g = linear_to_srgb(glow);
            float3 c = linear_to_srgb(tint.rgb);
            t = srgb_to_linear((g < 0.5) ? 2.0 * g * c : 1.0 - 2.0 * (1.0 - g) * (1.0 - c));
        } else {
            // カラー化: 光の明るさ (輝度) はそのままで、色をティント色にする
            t = tint.rgb * (luma(glow) / max(luma(tint.rgb), 1e-5));
        }
        glow = lerp(glow, t, saturate(tint.a));
    }
    if ((flags & 8) != 0) {
        float2 uv1 = layer_uv(float2(id.xy), l1_m, l1_c, l1_s);
        glow += tex2.SampleLevel(lin_border, uv1, 0).rgb * streak_color.rgb;
    }
    if ((flags & (1 << 22)) != 0) {
        // レンズダート: 広い光 (外側の段) にダートの模様を掛けて足す。光が届いた所だけにレンズの汚れが浮かぶ
        float3 wide = tex5.SampleLevel(lin_border, uv, 0).rgb * p0.z;
        float3 d;
        if ((flags & (1 << 23)) != 0) {
            d = procedural_dirt(float2(id.xy) + 0.5 - dirt_c.xy, dirt_p.z, dirt_p.y).xxx;
        } else {
            float4 im = tex4.SampleLevel(lin_border, layer_uv(float2(id.xy), dirt_m, dirt_c, dirt_s), 0);
            d = srgb_to_linear(max(im.rgb, 0.0));  // 乗算済みのまま (透明な所は 0 = 汚れなし)
        }
        glow += wide * d * dirt_p.x;
    }
    // 出力 (S6): 合成モード・元画像の不透明度・トーンマッピング・アンマルチ・ディザ
    bool gamma_off = (flags & 32) != 0;
    bool glow_only = (flags & 1) != 0;
    int blend = (flags >> 15) & 3;  // 0 = 加算, 1 = スクリーン, 2 = 比較(明)
    int tm = (flags >> 19) & 3;     // 0 = なし, 1 = ソフト, 2 = フィルミック, 3 = シネマ
    float4 b = base * p0.x;         // 元画像の不透明度 (乗算済みなので全体に掛ける)
    float3 e;
    if (gamma_off) {
        // ガンマ補正オフ: sRGB の値のまま計算 (AE の標準のグローに近い、白っぽく飛びやすい光)
        float3 g = (tm != 0) ? tonemap(glow, tm) : glow;
        if (glow_only) e = g;
        else if (blend == 1) e = b.rgb + saturate(g) * (1.0 - saturate(b.rgb));
        else if (blend == 2) e = max(b.rgb, g);
        else e = b.rgb + g;
    } else if (glow_only) {
        // グローのみ: 光を sRGB にする (黒の上に置くと光そのものになる)
        e = linear_to_srgb((tm != 0) ? tonemap(glow, tm) : glow);
    } else if (blend == 0) {
        // 加算: リニアで足し、光が無い所は元画像とまったく同じになるよう sRGB での「増えた分」だけを足す。
        // トーンマッピングは元画像 + 光 にかけて、増えた分 (光の肩の丸まり方) だけに効かせる。
        // 元画像は「黒の上に重ねた見た目」(乗算済みの sRGB の値そのもの) をリニアにする。色を α で割ってから
        // リニアにすると、文字の縁 (半透明) だけ足し方が足りず、内側と外側より暗い筋になる (S6 の実機で発見)
        float3 s = srgb_to_linear(max(b.rgb, 0.0));
        if (tm != 0) e = b.rgb + (linear_to_srgb(tonemap(s + glow, tm)) - linear_to_srgb(tonemap(s, tm)));
        else e = b.rgb + (linear_to_srgb(s + glow) - linear_to_srgb(s));
    } else {
        // スクリーン (1.0 で頭打ち) / 比較(明): 表示の値 (sRGB) で重ねる
        float3 g = linear_to_srgb((tm != 0) ? tonemap(glow, tm) : glow);
        e = (blend == 1) ? b.rgb + saturate(g) * (1.0 - saturate(b.rgb)) : max(b.rgb, g);
    }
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
    o = float4(e, a);
    out0[id.xy] = o;
}
