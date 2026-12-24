// 1.5.0: 絞り (アイリス) のグロー (すべてコンピュートシェーダ)
//
// 丸いグローの外側の段 (段 j 以上) を、レンズの絞りの形の光にする。段 j の光の元を、絞りの形の光 (核) と
// 2 次元 FFT でたたみ込み、段 j の「足し上げ」の結果にする (段 j より内側は glow.hlsl の cs_upcombine で今までどおり)。
// 核の式と段 j・FFT の大きさの決め方は core の IrisPlan (glow_plan.hpp)。
//
//   cs_iris_kernel   : 核を作り、行ごとに FFT (1 グループ = 1 行)
//   cs_iris_kernel_image : 核の形を画像の表 (tex2) から作るもの (1.8.0。ほかは cs_iris_kernel と同じ)
//   cs_iris_source   : 段 j の画像 (tex0) を、行ごとに FFT (光の元の範囲 ir_rect と段 j の外は 0 で埋める)
//   cs_iris_cols     : 列ごとに FFT (核・画像で共通。1 グループ = 1 列)
//   cs_iris_multiply : 画像 (tex0) と核 (tex1) の周波数を掛け (核の合計を帯の光の量に合わせる)、列ごとに逆 FFT
//   cs_iris_output   : 行ごとに逆 FFT して、段 j の大きさで書く。out1 = 広い光 (レンズダート用、光の割合を掛けたもの)
//   cs_iris_shift    : 色収差 (ずらし) のとき、R と B を読む位置をずらして書き直す (8x8 スレッド)
//   cs_iris_reduce   : 別のレイヤーの画像 (tex0) を縮める。形の表を CPU で作るために読み戻す (1.9.0。8x8 スレッド)
//   cs_iris_view     : 表示「絞りの形」: 形を黒の上に白で描く (1.9.0。8x8 スレッド)
//
// 3 つの色 (実数) は複素数 2 つ (R + iG, B + 0i) に詰めて float4 1 つ (re, im, re, im) で運ぶ。
// 実数の FFT は X(-k) = conj(X(k)) なので、掛けるときに R と G を分け直す。
// FFT は基数 2: ビット反転の位置に読み込み、2 点の組 (蝶) を段ごとに作る。1 グループ 256 スレッド、
// groupshared に 1 行 (最大 1024 = 16KB)。作業用の画像は R32G32B32A32_FLOAT (型付き UAV の読み込みは使わない)
Texture2D<float4> tex0 : register(t0);
Texture2D<float4> tex1 : register(t1);
Texture2D<float4> tex2 : register(t2);  // 1.8.0: 画像の形の表 (core の IrisShape。x = 平均の濃さ m, y = 濃さ S)
RWTexture2D<float4> out0 : register(u0);
RWTexture2D<float4> out1 : register(u1);
SamplerState lin_border : register(s0);  // 線形補間、範囲外は 0 (glow.hlsl と同じ)

cbuffer IrisParams : register(b0) {
    int4 ir_fft;       // (Nx, Ny, log2 Nx, log2 Ny)
    int4 ir_area;      // (段 j の幅, 高さ, 核の届く範囲 [px], 帯の数)
    int4 ir_flags;     // x: 1 = 広い光も書く (out1), 2 = 色収差は平行 (無ければ放射状)
    int4 ir_rect;      // 段 j で光の元が 0 でないかもしれない範囲 (x0, y0, x1, y1)。外は読まずに 0 (書いていないことがある。S16)
    float4 ir_shape;   // (1 扇の角度, cos(π / 羽根の数), 等面積の倍率 / 画像の形では 1 / いちばん遠い所, 丸み)
    float4 ir_phase;   // (1 つ目の角の向き / 画像の形では画像の右の向き [ラジアン], -, -, -)
    float4 ir_energy;  // 帯の光の量 (R, G, B)。核の合計をこれに合わせる
    float4 ir_wide;    // 広い光 = 結果 × これ (R, G, B)
    float4 ir_ca;      // 色収差: 平行 = (R のずれ u, v, B のずれ u, v) [uv] / 放射状 = (R の率, B の率, 中心の uv x, y)
    float4 ir_edge;    // 輪郭のくっきり (1.5.1): x = 1 なら帯ごとの平らな形 (ir_band_f) を足す
    float4 ir_band_a[16];  // 帯ごと (ρ0 [段 j の px], -, -, -)
    float4 ir_band_b[16];  // 帯ごと (1 / ρ1² の R, G, B, -)
    float4 ir_band_d[16];  // 帯ごと (密度 R, G, B, -)
    float4 ir_band_f[16];  // 帯ごと (輪郭のくっきりの平らな形の値 R, G, B, -。r < ρ1 で足す)
};

groupshared float4 ir_buf[1024];

uint bit_rev(uint i, uint bits) { return reversebits(i) >> (32u - bits); }

float2 cmul(float2 a, float2 b) { return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }
float2 conj2(float2 z) { return float2(z.x, -z.y); }
float2 div_2i(float2 z) { return float2(z.y, -z.x) * 0.5; }  // z / 2i

// ir_buf の 1 行 (ビット反転の位置に入れたもの) を FFT する。inv = 逆変換 (回転を逆向きに。1/N は掛けない)
void fft_line(uint tid, uint n, uint bits, bool inv) {
    const float sgn = inv ? 1.0 : -1.0;
    for (uint s = 0u; s < bits; ++s) {
        uint h = 1u << s;
        for (uint b = tid; b < n / 2u; b += 256u) {
            uint k = b & (h - 1u);
            uint i0 = ((b >> s) << (s + 1u)) + k;
            uint i1 = i0 + h;
            float sn, cs;
            sincos(sgn * 3.14159265358979 * (float)k / (float)h, sn, cs);
            float2 w = float2(cs, sn);
            float4 a = ir_buf[i0];
            float4 c = ir_buf[i1];
            float4 t = float4(cmul(c.xy, w), cmul(c.zw, w));
            ir_buf[i0] = a + t;
            ir_buf[i1] = a - t;
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

// 絞りの形の物差しで測った距離 (core の iris_norm と同じ)。形の縁までの距離は
// b(ψ) = lerp(cos(π/n) / cos ψ, 1, 丸み) (外接円の半径 1)。面積 π になるよう等面積の倍率を掛ける
float aperture_norm(float2 q) {
    float r = length(q);
    if (r <= 0.0) return 0.0;
    float u = (atan2(q.y, q.x) - ir_phase.x) / ir_shape.x;
    u -= floor(u);
    float psi = (u - 0.5) * ir_shape.x;
    float b = (1.0 - ir_shape.w) * ir_shape.y / cos(psi) + ir_shape.w;
    return r * ir_shape.z / b;
}

// 核の値 (core の iris_kernel_at と同じ): Σ帯 密度 × (1 / max(ρ0, r)² - 1 / ρ1²)₊
float3 kernel_at(float2 q) {
    float r = aperture_norm(q);
    float3 k = float3(0.0, 0.0, 0.0);
    int nb = ir_area.w;
    for (int i = 0; i < nb; ++i) {
        float m = max(ir_band_a[i].x, r);
        k += max(1.0 / (m * m) - ir_band_b[i].rgb, float3(0.0, 0.0, 0.0)) * ir_band_d[i].rgb;
        // 輪郭のくっきり (1.5.1): 帯の外側の大きさ ρ1 の平らな形 (core の iris_kernel_at と同じ)
        if (ir_edge.x > 0.5) {
            float3 t = r * r * ir_band_b[i].rgb;  // < 1 なら r < ρ1
            if (t.r < 1.0) k.r += ir_band_f[i].r;
            if (t.g < 1.0) k.g += ir_band_f[i].g;
            if (t.b < 1.0) k.b += ir_band_f[i].b;
        }
    }
    return k;
}

// 核の画素の値。中心の近く (6px 未満) と、輪郭のくっきりの平らな形の縁 (物差しで 2.5 未満) は値が急に変わるので
// 4x4 で平均する (core の iris_kernel_pixel と同じ)
float3 kernel_pixel(int2 d) {
    float2 q = float2(d);
    bool fine = length(q) < 6.0;
    if (ir_edge.x > 0.5) {
        float r = aperture_norm(q);
        int nb = ir_area.w;
        for (int i = 0; i < nb; ++i) {
            float3 gap = abs(float3(r, r, r) - 1.0 / sqrt(ir_band_b[i].rgb));
            float3 f = ir_band_f[i].rgb;
            if ((f.r > 0.0 && gap.r < 2.5) || (f.g > 0.0 && gap.g < 2.5) || (f.b > 0.0 && gap.b < 2.5)) fine = true;
        }
    }
    if (!fine) return kernel_at(q);
    float3 s = float3(0.0, 0.0, 0.0);
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) s += kernel_at(q + (float2(b, a) + 0.5) / 4.0 - 0.5);
    }
    return s / 16.0;
}

// ---- 画像の形 (1.8.0。core の iris_shape) ----
// 表の横 = 角度 (1024 等分 + 端をつなぐ 1 列)、縦 = 中心からの距離 (0〜いちばん遠い所を 511 等分)
static const float kShapeAngles = 1024.0, kShapeRadii = 512.0;

// 段 j の px → (表の横の uv, 中心からの距離 / いちばん遠い所 × ρ)
float2 image_polar(float2 q) {
    float r = length(q);
    float turn = 0.0;
    if (r > 0.0) turn = (atan2(q.y, q.x) - ir_phase.x) / 6.28318530717959;
    turn -= floor(turn);
    return float2((turn * kShapeAngles + 0.5) / (kShapeAngles + 1.0), r * ir_shape.z);
}

// 大きさ ρ の形の (m, S)。表の外 (いちばん遠い所より外) は m = 縁の値 / v²、S = 0
float2 image_shape(float2 p, float inv_rho) {
    float v = p.y * inv_rho;
    float2 s = tex2.SampleLevel(lin_border, float2(p.x, (min(v, 1.0) * (kShapeRadii - 1.0) + 0.5) / kShapeRadii), 0).xy;
    if (v > 1.0) s = float2(s.x / (v * v), 0.0);
    return s;
}

// 核の値 (core の iris_image_kernel_at と同じ): Σ帯 密度 × (m(r/ρ0) / ρ0² - m(r/ρ1) / ρ1²)₊ + 平らな形 × S(r/ρ1)
float3 image_kernel_at(float2 q) {
    float2 p = image_polar(q);
    float3 k = float3(0.0, 0.0, 0.0);
    int nb = ir_area.w;
    for (int i = 0; i < nb; ++i) {
        float inv0 = 1.0 / ir_band_a[i].x;
        float3 inv1 = ir_band_b[i].rgb;  // 1 / ρ1²
        float inner = image_shape(p, inv0).x * inv0 * inv0;
        // 外側の大きさは、ふつう 3 つの色で同じ (違うのは色ごとの半径の倍率・色収差のときの最後の段だけ)
        float2 g = image_shape(p, sqrt(inv1.g));
        float2 r = g, b = g;
        if (inv1.r != inv1.g) r = image_shape(p, sqrt(inv1.r));
        if (inv1.b != inv1.g) b = image_shape(p, sqrt(inv1.b));
        k += max(float3(inner, inner, inner) - float3(r.x, g.x, b.x) * inv1, float3(0.0, 0.0, 0.0)) * ir_band_d[i].rgb;
        if (ir_edge.x > 0.5) k += float3(r.y, g.y, b.y) * ir_band_f[i].rgb;
    }
    return k;
}

// 核の画素の値。中心の近くと、輪郭のくっきりの平らな形の縁 (画素の四隅で濃さが違う所) は 4x4 で平均する
float3 image_kernel_pixel(int2 d) {
    float2 q = float2(d);
    bool fine = length(q) < 6.0;
    if (ir_edge.x > 0.5 && !fine) {
        float2 p0 = image_polar(q + float2(-0.75, -0.75)), p1 = image_polar(q + float2(0.75, -0.75));
        float2 p2 = image_polar(q + float2(-0.75, 0.75)), p3 = image_polar(q + float2(0.75, 0.75));
        int nb = ir_area.w;
        for (int i = 0; i < nb; ++i) {
            for (int c = 0; c < 3; ++c) {
                // 色ごとの大きさが緑と同じなら、緑で見た結果と同じ
                if (c != 1 && ir_band_b[i][c] == ir_band_b[i].g) continue;
                float inv = sqrt(ir_band_b[i][c]);
                float4 s = float4(image_shape(p0, inv).y, image_shape(p1, inv).y, image_shape(p2, inv).y, image_shape(p3, inv).y);
                float hi = max(max(s.x, s.y), max(s.z, s.w)), lo = min(min(s.x, s.y), min(s.z, s.w));
                if (hi - lo > 0.05) fine = true;
            }
        }
    }
    if (!fine) return image_kernel_at(q);
    float3 s2 = float3(0.0, 0.0, 0.0);
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) s2 += image_kernel_at(q + (float2(b, a) + 0.5) / 4.0 - 0.5);
    }
    return s2 / 16.0;
}

[numthreads(256, 1, 1)]
void cs_iris_kernel(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.x, bits = (uint)ir_fft.z;
    int y = (int)gid.x;
    int dy = (y < ir_fft.y / 2) ? y : y - ir_fft.y;  // 画素の番号 → 核の中心からのずれ (折り返し)
    for (uint x = gt.x; x < n; x += 256u) {
        int dx = ((int)x < ir_fft.x / 2) ? (int)x : (int)x - ir_fft.x;
        float3 k = float3(0.0, 0.0, 0.0);
        if (abs(dx) <= ir_area.z && abs(dy) <= ir_area.z) k = kernel_pixel(int2(dx, dy));
        ir_buf[bit_rev(x, bits)] = float4(k, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, false);
    for (uint x2 = gt.x; x2 < n; x2 += 256u) out0[uint2(x2, gid.x)] = ir_buf[x2];
}

// 画像の形の核 (1.8.0)。形の引き方のほかは cs_iris_kernel と同じ
[numthreads(256, 1, 1)]
void cs_iris_kernel_image(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.x, bits = (uint)ir_fft.z;
    int y = (int)gid.x;
    int dy = (y < ir_fft.y / 2) ? y : y - ir_fft.y;
    for (uint x = gt.x; x < n; x += 256u) {
        int dx = ((int)x < ir_fft.x / 2) ? (int)x : (int)x - ir_fft.x;
        float3 k = float3(0.0, 0.0, 0.0);
        if (abs(dx) <= ir_area.z && abs(dy) <= ir_area.z) k = image_kernel_pixel(int2(dx, dy));
        ir_buf[bit_rev(x, bits)] = float4(k, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, false);
    for (uint x2 = gt.x; x2 < n; x2 += 256u) out0[uint2(x2, gid.x)] = ir_buf[x2];
}

[numthreads(256, 1, 1)]
void cs_iris_source(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.x, bits = (uint)ir_fft.z;
    int y = (int)gid.x;
    for (uint x = gt.x; x < n; x += 256u) {
        float4 v = float4(0.0, 0.0, 0.0, 0.0);
        if ((int)x >= ir_rect.x && (int)x < ir_rect.z && y >= ir_rect.y && y < ir_rect.w) v = float4(tex0.Load(int3(x, y, 0)).rgb, 0.0);
        ir_buf[bit_rev(x, bits)] = v;
    }
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, false);
    for (uint x2 = gt.x; x2 < n; x2 += 256u) out0[uint2(x2, gid.x)] = ir_buf[x2];
}

[numthreads(256, 1, 1)]
void cs_iris_cols(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.y, bits = (uint)ir_fft.w;
    for (uint y = gt.x; y < n; y += 256u) ir_buf[bit_rev(y, bits)] = tex0.Load(int3(gid.x, y, 0));
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, false);
    for (uint y2 = gt.x; y2 < n; y2 += 256u) out0[uint2(gid.x, y2)] = ir_buf[y2];
}

[numthreads(256, 1, 1)]
void cs_iris_multiply(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.y, bits = (uint)ir_fft.w;
    uint mx = (uint)ir_fft.x - 1u;
    uint kx = gid.x, kx2 = ((uint)ir_fft.x - kx) & mx;  // -k の列
    // 核の合計 (周波数 0): R + iG の実部・虚部と、B
    float4 k0 = tex1.Load(int3(0, 0, 0));
    float3 g = float3(0.0, 0.0, 0.0);
    if (k0.x > 1e-30) g.r = ir_energy.r / k0.x;
    if (k0.y > 1e-30) g.g = ir_energy.g / k0.y;
    if (k0.z > 1e-30) g.b = ir_energy.b / k0.z;
    for (uint ky = gt.x; ky < n; ky += 256u) {
        uint ky2 = (n - ky) & (n - 1u);
        float4 s = tex0.Load(int3(kx, ky, 0));
        float4 sm = tex0.Load(int3(kx2, ky2, 0));
        float4 k = tex1.Load(int3(kx, ky, 0));
        float4 km = tex1.Load(int3(kx2, ky2, 0));
        // R + iG を R と G に分け直す: R(k) = (Z(k) + conj Z(-k)) / 2、G(k) = (Z(k) - conj Z(-k)) / 2i
        float2 ar = 0.5 * (s.xy + conj2(sm.xy));
        float2 ag = div_2i(s.xy - conj2(sm.xy));
        float2 kr = 0.5 * (k.xy + conj2(km.xy));
        float2 kg = div_2i(k.xy - conj2(km.xy));
        float2 yr = cmul(ar, kr) * g.r;
        float2 yg = cmul(ag, kg) * g.g;
        float2 yb = cmul(s.zw, k.zw) * g.b;
        ir_buf[bit_rev(ky, bits)] = float4(yr + float2(-yg.y, yg.x), yb);  // R + iG に詰め直す
    }
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, true);
    // 次の行の逆 FFT が読むのは段 j の高さまで
    for (uint y2 = gt.x; y2 < (uint)ir_area.y; y2 += 256u) out0[uint2(kx, y2)] = ir_buf[y2];
}

[numthreads(256, 1, 1)]
void cs_iris_output(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.x, bits = (uint)ir_fft.z;
    for (uint x = gt.x; x < n; x += 256u) ir_buf[bit_rev(x, bits)] = tex0.Load(int3(x, gid.x, 0));
    GroupMemoryBarrierWithGroupSync();
    fft_line(gt.x, n, bits, true);
    float scale = 1.0 / ((float)ir_fft.x * (float)ir_fft.y);
    for (uint x2 = gt.x; x2 < (uint)ir_area.x; x2 += 256u) {
        float4 v = ir_buf[x2] * scale;
        // 光は負にならない (計算の誤差を切る)。上は R16G16B16A16_FLOAT に入る値まで (1.8.2。超えると Inf になって周りに広がる)
        float3 c = clamp(float3(v.x, v.y, v.z), float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0));
        out0[uint2(x2, gid.x)] = float4(c, 0.0);
        if ((ir_flags.x & 1) != 0) out1[uint2(x2, gid.x)] = float4(c * ir_wide.rgb, 0.0);
    }
}

[numthreads(8, 8, 1)]
void cs_iris_shift(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_area.xy)) return;
    // cs_upcombine の色収差と同じ向き: R を -ずれ、B を +ずれ の位置から読む。ずれ幅は帯の段の位置の平均
    float2 uv = (float2(id.xy) + 0.5) / float2(ir_area.xy);
    float2 dr = ir_ca.xy, db = ir_ca.zw;
    if ((ir_flags.x & 2) == 0) {
        dr = (uv - ir_ca.zw) * ir_ca.x;
        db = (uv - ir_ca.zw) * ir_ca.y;
    }
    float3 c = float3(tex0.SampleLevel(lin_border, uv - dr, 0).r, tex0.Load(int3(id.xy, 0)).g,
                      tex0.SampleLevel(lin_border, uv + db, 0).b);
    out0[id.xy] = float4(c, 0.0);
    if ((ir_flags.x & 1) != 0) out1[id.xy] = float4(c * ir_wide.rgb, 0.0);
}

// 別のレイヤーの画像から形を作る (1.9.0): 範囲 ir_rect を f × f 画素 (f = ir_fft.x) ずつ平均する。大きさは ir_area.xy。
// 端の、f 画素に足りない所は、ある分だけで平均する (core の iris_mask の read)。値は 0〜1 に切る (NaN は 0)
[numthreads(8, 8, 1)]
void cs_iris_reduce(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_area.xy)) return;
    int2 p0 = ir_rect.xy + int2(id.xy) * ir_fft.x;
    int2 p1 = min(p0 + ir_fft.x, ir_rect.zw);
    float4 s = float4(0.0, 0.0, 0.0, 0.0);
    for (int y = p0.y; y < p1.y; ++y) {
        for (int x = p0.x; x < p1.x; ++x) {
            float4 c = tex0.Load(int3(x, y, 0));
            s += saturate(((asuint(c) & 0x7fffffffu) > 0x7f800000u) ? float4(0.0, 0.0, 0.0, 0.0) : c);
        }
    }
    int2 n = max(p1 - p0, 1);
    out0[id.xy] = s / float(n.x * n.y);
}

// 表示「絞りの形」(1.9.0): 形 (多角形 / 画像・レイヤーの表 tex2) の濃さを、画像の中心に描く。
// ir_area.xy = 画像の大きさ、ir_ca.x = 同じ面積の円の半径 [px]、ir_ca.y = 転送関数 (0 = sRGB, 1 = べき, 2 = そのまま), ir_ca.z = γ、
// ir_flags.x = 1 なら表を引く
[numthreads(8, 8, 1)]
void cs_iris_view(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_area.xy)) return;
    float2 q = float2(id.xy) + 0.5 - 0.5 * float2(ir_area.xy);
    float v = 0.0;
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) {
            float2 p = q + (float2(b, a) + 0.5) / 4.0 - 0.5;
            if (ir_flags.x != 0) v += image_shape(image_polar(p), 1.0 / ir_ca.x).y;
            else v += (aperture_norm(p) < ir_ca.x) ? 1.0 : 0.0;
        }
    }
    v = saturate(v / 16.0);
    if (ir_ca.y < 0.5) v = (v <= 0.0031308) ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
    else if (ir_ca.y < 1.5) v = pow(v, 1.0 / ir_ca.z);
    out0[id.xy] = float4(v, v, v, 1.0);
}
