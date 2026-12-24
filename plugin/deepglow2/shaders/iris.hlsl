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
//   cs_fine_*        : 段 j より細かい段 (元の解像度など) で計算するもの (1.10.0)。説明は「細かい段での計算」に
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
    int4 ir_fft;       // (Nx, Ny, log2 Nx, log2 Ny)。cs_fine_* では (Nx, Ny, -, -)
    int4 ir_area;      // (段 j の幅, 高さ, 核の届く範囲 [px], 帯の数)
    int4 ir_flags;     // x: 1 = 広い光も書く (out1), 2 = 色収差は平行 (無ければ放射状)
    int4 ir_rect;      // 段 j で光の元が 0 でないかもしれない範囲 (x0, y0, x1, y1)。外は読まずに 0 (書いていないことがある。S16)
    float4 ir_shape;   // (1 扇の角度, cos(π / 羽根の数), 等面積の倍率 / 画像の形では 1 / いちばん遠い所, 丸み)
    float4 ir_phase;   // (1 つ目の角の向き / 画像の形では画像の右の向き [ラジアン], -, -, -)
    float4 ir_energy;  // 帯の光の量 (R, G, B)。核の合計をこれに合わせる
    float4 ir_wide;    // 広い光 = 結果 × これ (R, G, B)
    float4 ir_ca;      // 色収差: 平行 = (R のずれ u, v, B のずれ u, v) [uv] / 放射状 = (R の率, B の率, 中心の uv x, y)
    float4 ir_edge;    // 輪郭のくっきり (1.5.1): x = 1 なら帯ごとの平らな形 (ir_band_f) を足す。
                       // y = 数を決めて重ねる形の数 (1.10.0。ir_step_*)
    float4 ir_band_a[16];  // 帯ごと (ρ0 [段 j の px], -, -, -)
    float4 ir_band_b[16];  // 帯ごと (1 / ρ1² の R, G, B, -)
    float4 ir_band_d[16];  // 帯ごと (密度 R, G, B, -)
    float4 ir_band_f[16];  // 帯ごと (輪郭のくっきりの平らな形の値 R, G, B, -。r < ρ1 で足す)
    float4 ir_step_a[32];  // 重なりの数を決めたとき (1.10.0): 形ごと (1 / ρ² の R, G, B, -)
    float4 ir_step_f[32];  // 形ごと (値 R, G, B, -。r < ρ で足す)
    // 細かい段での計算 (1.10.0)
    int4 ir_line_in;   // cs_fine_fft: (入力の番号のずれ, 入力の数, 読む位置のずれ, 読む行の位置のずれ)
                       // cs_fine_kernel*: (核の中心の画素 x, y, 描く大きさ x, y)
    int4 ir_line_out;  // cs_fine_fft: (出力の番号のずれ, 出力の数, 1 行を分ける数, -)
    float4 ir_fine;    // (cs_fine_fft の最後に掛ける値, cs_fine_multiply で核に掛ける値 (0 = 核の合計を ir_energy に合わせる), -, -)
    float4 ir_map;     // 画素のずれ → 形を測るときのずれ (m00, m01, m10, m11)。cs_fine_merge ではキャンバス → 作業空間 (A)
    float4 ir_mid;     // cs_fine_merge: (キャンバスの中心 x, y, 作業空間での中心の位置 x, y)
    float4 ir_uv1;     // cs_fine_merge: 内側の光 (tex1) の uv = 位置 × xy + zw
    float4 ir_uv2;     // cs_fine_merge: 広い光の内側の段の分 (tex2) の uv = 位置 × xy + zw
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
    int ns = (int)ir_edge.y;  // 数を決めて重ねる形 (1.10.0)
    for (int j = 0; j < ns; ++j) k += (r * r * ir_step_a[j].rgb < 1.0) ? ir_step_f[j].rgb : float3(0.0, 0.0, 0.0);
    return k;
}

// 画素のずれ → 形を測るときのずれ (1.10.0: キャンバスの上で計算するときだけ、縦横比の分を戻す)
static const float4 kSame = float4(1.0, 0.0, 0.0, 1.0);
float2 mapped(float2 d, float4 m) { return float2(m.x * d.x + m.y * d.y, m.z * d.x + m.w * d.y); }

// 核の画素の値。中心の近く (6px 未満) と、輪郭のくっきりの平らな形の縁 (物差しで 2.5 未満) は値が急に変わるので
// 4x4 で平均する (core の iris_kernel_pixel と同じ)
float3 kernel_pixel(int2 d, float4 m) {
    float2 q = mapped(float2(d), m);
    bool fine = length(q) < 6.0;
    int ns = (int)ir_edge.y;
    if (ir_edge.x > 0.5 || ns > 0) {
        float r = aperture_norm(q);
        int nb = ir_area.w;
        for (int i = 0; i < nb; ++i) {
            float3 gap = abs(float3(r, r, r) - 1.0 / sqrt(ir_band_b[i].rgb));
            float3 f = ir_band_f[i].rgb;
            if ((f.r > 0.0 && gap.r < 2.5) || (f.g > 0.0 && gap.g < 2.5) || (f.b > 0.0 && gap.b < 2.5)) fine = true;
        }
        for (int j = 0; j < ns; ++j) {
            float3 gap2 = abs(float3(r, r, r) - 1.0 / sqrt(ir_step_a[j].rgb));
            float3 f2 = ir_step_f[j].rgb;
            if ((f2.r > 0.0 && gap2.r < 2.5) || (f2.g > 0.0 && gap2.g < 2.5) || (f2.b > 0.0 && gap2.b < 2.5)) fine = true;
        }
    }
    if (!fine) return kernel_at(q);
    float3 s = float3(0.0, 0.0, 0.0);
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) s += kernel_at(mapped(float2(d) + (float2(b, a) + 0.5) / 4.0 - 0.5, m));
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
    int ns = (int)ir_edge.y;  // 数を決めて重ねる形 (1.10.0)
    for (int j = 0; j < ns; ++j) {
        float3 a = ir_step_a[j].rgb;  // 1 / ρ²。帯と同じく、ふつう 3 つの色で同じ
        float vg = image_shape(p, sqrt(a.g)).y, vr = vg, vb = vg;
        if (a.r != a.g) vr = image_shape(p, sqrt(a.r)).y;
        if (a.b != a.g) vb = image_shape(p, sqrt(a.b)).y;
        k += float3(vr, vg, vb) * ir_step_f[j].rgb;
    }
    return k;
}

// 大きさ 1 / inv の形の濃さが、画素の四隅 (p0〜p3) で違う = 形の縁か
bool image_edge(float2 p0, float2 p1, float2 p2, float2 p3, float inv) {
    float4 s = float4(image_shape(p0, inv).y, image_shape(p1, inv).y, image_shape(p2, inv).y, image_shape(p3, inv).y);
    return max(max(s.x, s.y), max(s.z, s.w)) - min(min(s.x, s.y), min(s.z, s.w)) > 0.05;
}

// 核の画素の値。中心の近くと、輪郭のくっきりの平らな形の縁 (画素の四隅で濃さが違う所) は 4x4 で平均する
float3 image_kernel_pixel(int2 d, float4 m) {
    float2 q = mapped(float2(d), m);
    bool fine = length(q) < 6.0;
    int ns = (int)ir_edge.y;
    if ((ir_edge.x > 0.5 || ns > 0) && !fine) {
        float2 p0 = image_polar(mapped(float2(d) + float2(-0.75, -0.75), m)), p1 = image_polar(mapped(float2(d) + float2(0.75, -0.75), m));
        float2 p2 = image_polar(mapped(float2(d) + float2(-0.75, 0.75), m)), p3 = image_polar(mapped(float2(d) + float2(0.75, 0.75), m));
        int nb = (ir_edge.x > 0.5) ? ir_area.w : 0;
        for (int i = 0; i < nb; ++i) {
            for (int c = 0; c < 3; ++c) {
                // 色ごとの大きさが緑と同じなら、緑で見た結果と同じ
                if (c != 1 && ir_band_b[i][c] == ir_band_b[i].g) continue;
                if (image_edge(p0, p1, p2, p3, sqrt(ir_band_b[i][c]))) fine = true;
            }
        }
        for (int j = 0; j < ns; ++j) {
            for (int e = 0; e < 3; ++e) {
                if (e != 1 && ir_step_a[j][e] == ir_step_a[j].g) continue;
                if (image_edge(p0, p1, p2, p3, sqrt(ir_step_a[j][e]))) fine = true;
            }
        }
    }
    if (!fine) return image_kernel_at(q);
    float3 s2 = float3(0.0, 0.0, 0.0);
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) s2 += image_kernel_at(mapped(float2(d) + (float2(b, a) + 0.5) / 4.0 - 0.5, m));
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
        if (abs(dx) <= ir_area.z && abs(dy) <= ir_area.z) k = kernel_pixel(int2(dx, dy), kSame);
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
        if (abs(dx) <= ir_area.z && abs(dy) <= ir_area.z) k = image_kernel_pixel(int2(dx, dy), kSame);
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

// 核に掛ける値: 核の合計 (周波数 0。R + iG の実部・虚部と、B) を、光の量 ir_energy に合わせる
float3 kernel_gain() {
    float4 k0 = tex1.Load(int3(0, 0, 0));
    float3 g = float3(0.0, 0.0, 0.0);
    if (k0.x > 1e-30) g.r = ir_energy.r / k0.x;
    if (k0.y > 1e-30) g.g = ir_energy.g / k0.y;
    if (k0.z > 1e-30) g.b = ir_energy.b / k0.z;
    return g;
}

// 画像と核の、周波数 k での積。s・k = 周波数 k の値、sm・km = 周波数 -k の値
float4 spectrum(float4 s, float4 sm, float4 k, float4 km, float3 g) {
    // R + iG を R と G に分け直す: R(k) = (Z(k) + conj Z(-k)) / 2、G(k) = (Z(k) - conj Z(-k)) / 2i
    float2 ar = 0.5 * (s.xy + conj2(sm.xy));
    float2 ag = div_2i(s.xy - conj2(sm.xy));
    float2 kr = 0.5 * (k.xy + conj2(km.xy));
    float2 kg = div_2i(k.xy - conj2(km.xy));
    float2 yr = cmul(ar, kr) * g.r;
    float2 yg = cmul(ag, kg) * g.g;
    float2 yb = cmul(s.zw, k.zw) * g.b;
    return float4(yr + float2(-yg.y, yg.x), yb);  // R + iG に詰め直す
}

[numthreads(256, 1, 1)]
void cs_iris_multiply(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    uint n = (uint)ir_fft.y, bits = (uint)ir_fft.w;
    uint mx = (uint)ir_fft.x - 1u;
    uint kx = gid.x, kx2 = ((uint)ir_fft.x - kx) & mx;  // -k の列
    float3 g = kernel_gain();
    for (uint ky = gt.x; ky < n; ky += 256u) {
        int3 at = int3(kx, ky, 0), at2 = int3(kx2, (n - ky) & (n - 1u), 0);
        ir_buf[bit_rev(ky, bits)] = spectrum(tex0.Load(at), tex0.Load(at2), tex1.Load(at), tex1.Load(at2), g);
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

// ---- 細かい段での計算 (1.10.0。core の IrisFine) ----
// 段 j より細かい段 (元の解像度まで) の画像を、同じ形・同じ量の光とたたみ込む。
//   cs_fine_kernel(_image) : 核を描く (8x8 スレッド。核の中心 = 画素 ir_line_in.xy)
//   cs_fine_fft            : 行か列ごとの FFT・逆 FFT (1 グループ = 1 行を ir_line_out.z 個に分けた 1 つ)
//   cs_fine_multiply       : 画像 (tex0) と核 (tex1) の周波数を掛ける (8x8 スレッド。上半分だけ動かす)
//   cs_fine_merge          : 結果 (tex0。光の届く範囲 ir_rect だけの画像) に内側の段の光 (tex1) を足して、その段の大きさで書く (8x8 スレッド)
//
// FFT の 1 辺は N = 512 S (S = 1〜8)。1 行を S 個のグループに分け、グループ q が X[S k + q] (k = 0〜511) を作る:
//   X[S k + q] = Σ_m W_512^(m k) { W_N^(m q) Σ_p x[m + 512 p] W_S^(p q) }    (m = 0〜511, p = 0〜S-1, W_n = e^(∓2πi / n))
// { } を読み込みながら作り、外側は 512 点の FFT (基数 8 を 3 段。64 スレッドが 8 点ずつ)。S 個に分けるので groupshared は 8KB で済む

// e^(2πi k / n)。k と n は整数 (4 k が 2^24 まで)。GPU の sin・cos は誤差が大きいことがある (D3D11 の決まりは 0.0008 まで) ので、
// 1/8 周の中に直して多項式で計算する
float2 unit_root(float k, float n) {
    float quarter = floor(4.0 * k / n + 0.5);
    precise float x = (4.0 * k - quarter * n) / n * 1.5707963267949;
    float x2 = x * x;
    float sn = x + x * x2 * (-1.0 / 6.0 + x2 * (1.0 / 120.0 + x2 * (-1.0 / 5040.0 + x2 / 362880.0)));
    float cs = 1.0 + x2 * (-0.5 + x2 * (1.0 / 24.0 + x2 * (-1.0 / 720.0 + x2 / 40320.0)));
    uint turn = (uint)quarter;
    float2 v = ((turn & 1u) != 0u) ? float2(-sn, cs) : float2(cs, sn);
    return ((turn & 2u) != 0u) ? -v : v;
}

// 複素数 2 つ (float4) に w を掛ける / ±i を掛ける
float4 cmul2(float4 v, float2 w) { return float4(cmul(v.xy, w), cmul(v.zw, w)); }
float4 quarter_turn(float4 v, float sgn) { return float4(-v.y, v.x, -v.w, v.z) * sgn; }

// 8 点の FFT (sgn = -1 で変換、+1 で逆変換)
void fft8(inout float4 v[8], float sgn) {
    const float h = 0.70710678118655;
    float4 a0 = v[0] + v[4], a4 = v[0] - v[4];
    float4 a1 = v[1] + v[5], a5 = cmul2(v[1] - v[5], float2(h, sgn * h));
    float4 a2 = v[2] + v[6], a6 = quarter_turn(v[2] - v[6], sgn);
    float4 a3 = v[3] + v[7], a7 = cmul2(v[3] - v[7], float2(-h, sgn * h));
    float4 b0 = a0 + a2, b2 = a0 - a2, b1 = a1 + a3, b3 = quarter_turn(a1 - a3, sgn);
    float4 b4 = a4 + a6, b6 = a4 - a6, b5 = a5 + a7, b7 = quarter_turn(a5 - a7, sgn);
    v[0] = b0 + b1;
    v[4] = b0 - b1;
    v[2] = b2 + b3;
    v[6] = b2 - b3;
    v[1] = b4 + b5;
    v[5] = b4 - b5;
    v[3] = b6 + b7;
    v[7] = b6 - b7;
}

// 8 点に w^0〜w^7 を掛ける
void twist8(inout float4 v[8], float2 w) {
    float2 w2 = cmul(w, w), w3 = cmul(w2, w), w4 = cmul(w2, w2);
    v[1] = cmul2(v[1], w);
    v[2] = cmul2(v[2], w2);
    v[3] = cmul2(v[3], w3);
    v[4] = cmul2(v[4], w4);
    v[5] = cmul2(v[5], cmul(w4, w));
    v[6] = cmul2(v[6], cmul(w3, w3));
    v[7] = cmul2(v[7], cmul(w4, w3));
}

// ir_flags.x: 1 = 列ごと (無ければ行ごと), 2 = 逆変換, 4 = 入力は段の画像 (4 つ目の値を読まない),
//             8 = 最後 (ir_fine.x を掛け、光の範囲に切って書く)
[numthreads(64, 1, 1)]
void cs_fine_fft(uint3 gid : SV_GroupID, uint3 gt : SV_GroupThreadID) {
    const bool cols = (ir_flags.x & 1) != 0;
    const float sgn = ((ir_flags.x & 2) != 0) ? 1.0 : -1.0;
    const uint parts = (uint)ir_line_out.z, n = parts * 512u, q = gid.x, t = gt.x;
    float4 v[8];
    [unroll] for (uint r0 = 0u; r0 < 8u; ++r0) v[r0] = float4(0.0, 0.0, 0.0, 0.0);
    // 読み込み: スレッド t は m = t + 64 r の 8 つ。入力の番号 i は、画像の中の (i + ずれ) mod N 番目 (数を超えたら 0)
    for (uint p = 0u; p < parts; ++p) {
        float2 w = unit_root((float)((p * q) % parts), (float)parts);
        w.y *= sgn;
        [unroll] for (uint r1 = 0u; r1 < 8u; ++r1) {
            uint i = t + 64u * r1 + 512u * p + (uint)ir_line_in.x;
            if (i >= n) i -= n;
            if (i < (uint)ir_line_in.y) {
                int along = (int)i + ir_line_in.z, line_at = (int)gid.y + ir_line_in.w;
                float4 x = tex0.Load(cols ? int3(line_at, along, 0) : int3(along, line_at, 0));
                if ((ir_flags.x & 4) != 0) x.w = 0.0;
                v[r1] += cmul2(x, w);
            }
        }
    }
    [unroll] for (uint r2 = 0u; r2 < 8u; ++r2) {
        float2 w = unit_root((float)((t + 64u * r2) * q), (float)n);
        w.y *= sgn;
        v[r2] = cmul2(v[r2], w);
    }
    // 512 点の FFT: 読み込んだ 8 つは、8 進の桁を逆に並べたときに隣り合うので、そのまま 1 段目になる
    fft8(v, sgn);
    uint at = (t & 7u) * 64u + (t >> 3u) * 8u;
    [unroll] for (uint r3 = 0u; r3 < 8u; ++r3) ir_buf[at + r3] = v[r3];
    GroupMemoryBarrierWithGroupSync();
    uint k = t & 7u;
    at = (t >> 3u) * 64u + k;
    [unroll] for (uint r4 = 0u; r4 < 8u; ++r4) v[r4] = ir_buf[at + 8u * r4];
    float2 w1 = unit_root((float)k, 64.0);
    twist8(v, float2(w1.x, sgn * w1.y));
    fft8(v, sgn);
    [unroll] for (uint r5 = 0u; r5 < 8u; ++r5) ir_buf[at + 8u * r5] = v[r5];
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint r6 = 0u; r6 < 8u; ++r6) v[r6] = ir_buf[t + 64u * r6];
    float2 w3 = unit_root((float)t, 512.0);
    twist8(v, float2(w3.x, sgn * w3.y));
    fft8(v, sgn);
    [unroll] for (uint r7 = 0u; r7 < 8u; ++r7) {
        uint o = parts * (t + 64u * r7) + q + (uint)ir_line_out.x;
        if (o >= n) o -= n;
        if (o < (uint)ir_line_out.y) {
            float4 x = v[r7];
            // 光は負にならない (計算の誤差を切る)。上は R16G16B16A16_FLOAT に入る値まで
            if ((ir_flags.x & 8) != 0) x = float4(clamp(x.xyz * ir_fine.x, float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0)), 0.0);
            out0[cols ? uint2(gid.y, o) : uint2(o, gid.y)] = x;
        }
    }
}

[numthreads(8, 8, 1)]
void cs_fine_kernel(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_line_in.zw)) return;
    out0[id.xy] = float4(kernel_pixel(int2(id.xy) - ir_line_in.xy, ir_map), 0.0);
}

[numthreads(8, 8, 1)]
void cs_fine_kernel_image(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_line_in.zw)) return;
    out0[id.xy] = float4(image_kernel_pixel(int2(id.xy) - ir_line_in.xy, ir_map), 0.0);
}

// 周波数 k と -k は同じ 2 点を読むので、上半分 (y = 0〜Ny/2) だけを動かして 2 つとも書く。
// y = 0 と Ny/2 の行は相手も同じ行にいるので、それぞれが自分の分だけを書く
[numthreads(8, 8, 1)]
void cs_fine_multiply(uint3 id : SV_DispatchThreadID) {
    uint2 n = (uint2)ir_fft.xy;
    uint half_y = n.y / 2u;
    if (id.x >= n.x || id.y > half_y) return;
    // 核の一部しか入れていないときは合計を合わせられないので、決まった値を掛ける
    float3 g = (ir_fine.y > 0.0) ? ir_fine.yyy : kernel_gain();
    uint2 at = id.xy, at2 = uint2((id.x == 0u) ? 0u : n.x - id.x, (id.y == 0u) ? 0u : n.y - id.y);
    float4 s = tex0.Load(int3(at, 0)), sm = tex0.Load(int3(at2, 0)), k = tex1.Load(int3(at, 0)), km = tex1.Load(int3(at2, 0));
    out0[at] = spectrum(s, sm, k, km, g);
    if (id.y != 0u && id.y != half_y) out0[at2] = spectrum(sm, s, km, k, g);
}

// ir_flags.x: 1 = 広い光も書く (out1), 2 = 色収差は平行, 4 = 色収差 (ずらし) あり, 8 = 内側の段の光 (tex1) を足す,
//             16 = tex1 はキャンバスから作業空間へ直して読む (無ければ同じ大きさ), 32 = 広い光に tex2 (内側の段の分) を足す
// ir_ca: 平行 = (R のずれ x, y, B のずれ x, y) [px] / 放射状 = (R の率, B の率, 中心 x, y [px])
[numthreads(8, 8, 1)]
void cs_fine_merge(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= ir_area.xy)) return;
    float2 p = float2(id.xy) + 0.5;
    int2 at = int2(id.xy) - ir_rect.xy, size = ir_rect.zw - ir_rect.xy;
    float3 c = float3(0.0, 0.0, 0.0);
    if (all(at >= 0) && all(at < size)) c = tex0.Load(int3(at, 0)).rgb;
    if ((ir_flags.x & 4) != 0) {
        float2 dr = ir_ca.xy, db = ir_ca.zw;
        if ((ir_flags.x & 2) == 0) {
            dr = (p - ir_ca.zw) * ir_ca.x;
            db = (p - ir_ca.zw) * ir_ca.y;
        }
        float2 r = (p - float2(ir_rect.xy) - dr) / float2(size), b = (p - float2(ir_rect.xy) + db) / float2(size);
        c.r = tex0.SampleLevel(lin_border, r, 0).r;
        c.b = tex0.SampleLevel(lin_border, b, 0).b;
    }
    float3 wide = c * ir_wide.rgb;
    float2 u = p;
    if ((ir_flags.x & 16) != 0) u = mapped(p - ir_mid.xy, ir_map) + ir_mid.zw;
    if ((ir_flags.x & 8) != 0) {
        if ((ir_flags.x & 16) != 0) c += tex1.SampleLevel(lin_border, u * ir_uv1.xy + ir_uv1.zw, 0).rgb;
        else c += tex1.Load(int3(id.xy, 0)).rgb;
    }
    if ((ir_flags.x & 32) != 0) wide += tex2.SampleLevel(lin_border, u * ir_uv2.xy + ir_uv2.zw, 0).rgb;
    out0[id.xy] = float4(c, 0.0);
    if ((ir_flags.x & 1) != 0) out1[id.xy] = float4(wide, 0.0);
}
