#!/usr/bin/env python3
"""glow.hlsl と同じ計算を CPU (numpy / OpenCV) でなぞって、見た目を試算する。

GPU の無い環境で、明るさの基準 (core の kBaseGain) や半径の対応を決めるのに使う。
式を変えたら glow.hlsl・core/glow_plan と一緒にそろえること。

注意 (1.4.2): この試算は S7 の式 (段を 2^n に揃える前のピラミッドなど) のままで、S8 以降の変更 (段の中心合わせ・
段 0 の合成・光条・光芒・色空間など) は入っていない。1.4.0 と同じ動きかどうかは tools/emu_compare で確かめる。
1.8.1 の筋 (段が少ないときなめらかに作る) は入っている。余白を広げる分は入っていない。
1.8.2 で変わったのは余白の大きさ (core の margin.cpp) だけで、グローの式は同じ。余白の新しい決め方はここには入っていない。
1.5.0 の絞り (アイリス) もここには入っていない。絞りの式 (核の形) は core/src/iris.cpp と iris.hlsl にあり、
tools/emu_compare/iris_check.py が同じ式を numpy で作り直してシェーダの結果と比べる。見本は iris_samples.py が本物のシェーダで描く。
使い方: python3 tools/simulate_glow.py 出力.png
"""
import math
import sys

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

# core/glow_plan.hpp と同じ値
K_BASE_GAIN = 0.25
K_GAUSS_GAIN = 1.0
K_STREAK_GAIN = 0.15
K_TAIL = 2.0
K_ASPECT_STOPS = 3.0
K_STREAK_THIN_STOPS = 7.0
K_STREAK_SMOOTH = (2.0, 2.4)  # 実数の段数がこの間で、なめらかに作る筋 (1.8.1) から今までの作り方へ移る
K_MAX_WARP_TAPS = 128
QUALITY = {  # blur_sigma, taps, down13, up_tent, level_sigma0
    0: (0.8, 2, False, False, 1.0),
    1: (1.0, 2, True, True, 1.25),
    2: (1.5, 4, True, True, 1.7),
}


def pyramid_sizes(w, h, n):
    out = []
    for _ in range(n):
        out.append((w, h))
        w, h = max(1, (w + 1) // 2), max(1, (h + 1) // 2)
    return out


def max_levels(w, h):
    n, s = 1, min(w, h)
    while (s >> n) >= 2 and n < 16:
        n += 1
    return n


def aspect_axes(aspect):
    e = min(max(aspect, 0.0), 2.0) - 1.0
    k = 2.0 ** (-K_ASPECT_STOPS * abs(e))
    return (k if e < 0 else 1.0), (k if e > 0 else 1.0)


def blur_variance(sigma, taps):
    k = [math.exp(-0.5 * n * n / (sigma * sigma)) for n in range(-taps, taps + 1)]
    return sum(v * n * n for v, n in zip(k, range(-taps, taps + 1))) / sum(k)


def smooth_sigma(sigma, taps, k):
    """B スプラインで縮める・拡大するときに増える広がり (k × 5/12) を引いた、横のぼかしの σ (core の smooth_blur_kernel)"""
    want, lo, hi = blur_variance(sigma, taps) - k * 5 / 12, 0.1, sigma
    for _ in range(50):
        mid = 0.5 * (lo + hi)
        lo, hi = (mid, hi) if blur_variance(mid, taps) < want else (lo, mid)
    return hi


def bspline(t):
    t = np.abs(t)
    return (np.maximum(2 - t, 0) ** 3 - 4 * np.maximum(1 - t, 0) ** 3) / 6


def level_weights(mode, falloff, gain, target, s0, by_size):
    if mode == 1:
        f = math.log2(max(target, 1e-9) / s0)
        if f <= 0:
            ws = [min(max(target / s0, 0.0), 1.0)]
        else:
            i0, t = int(math.floor(f)), f - math.floor(f)
            if i0 + 1 >= by_size:
                ws = [0.0] * by_size
                ws[-1] = 1.0
            else:
                ws = [0.0] * (i0 + 2)
                ws[i0], ws[i0 + 1] = 1 - t, t
        while len(ws) > 1 and ws[-1] <= 0:
            ws.pop()
        return [v * K_GAUSS_GAIN for v in ws]
    real = math.log2(max(target, 1e-9) / s0) + 1.0
    if real <= 1.0:
        levels, fade = 1, min(max(target / s0, 0.0), 1.0)
    else:
        levels = math.ceil(real - 1e-9)
        fade = real - (levels - 1)
        if levels > by_size:
            levels, fade = by_size, 1.0
    p = min(max(falloff, 0.25), 6.0)
    ws = [2.0 ** (i * (2.0 - p)) * gain for i in range(levels)]
    ws[-1] *= fade
    return ws


def sample_gradient(stops, t):
    if not stops:
        return np.ones(3)
    stops = sorted(stops, key=lambda x: x[0])
    t = min(max(t, 0.0), 1.0)
    if t <= stops[0][0]:
        return np.array(stops[0][1], float)
    if t >= stops[-1][0]:
        return np.array(stops[-1][1], float)
    for (pa, ca), (pb, cb) in zip(stops, stops[1:]):
        if t <= pb:
            f = (t - pa) / (pb - pa) if pb - pa > 1e-12 else 1.0
            return np.array(ca, float) + (np.array(cb, float) - np.array(ca, float)) * f
    return np.array(stops[-1][1], float)


def build_layer(radius, kx, ky, angle, mode, falloff, gain, downsample, cw, ch, q, rgb_radius=(1, 1, 1), tint=None):
    if radius <= 0:
        return None
    kx = min(max(kx, 1 / K_MAX_WARP_TAPS), 1.0)
    ky = min(max(ky, 1 / K_MAX_WARP_TAPS), 1.0)
    m = min(kx, ky)
    L = dict(stretched=False, A=np.eye(2), B=np.eye(2), taps=1, step=np.zeros(2))
    raw = (cw, ch)
    if abs(kx - ky) > 1e-9:
        sx, sy = m / kx, m / ky
        th = math.radians(angle)
        c, sn = math.cos(th), math.sin(th)
        A = np.array([[sx * c, sx * sn], [-sy * sn, sy * c]])
        B = np.array([[c / sx, -sn / sy], [sn / sx, c / sy]])
        hx = (abs(A[0, 0]) * cw + abs(A[0, 1]) * ch) * 0.5
        hy = (abs(A[1, 0]) * cw + abs(A[1, 1]) * ch) * 0.5
        raw = (max(1, math.ceil(2 * hx - 1e-6)), max(1, math.ceil(2 * hy - 1e-6)))
        x_major = sx <= sy
        major = 1 / sx if x_major else 1 / sy
        d = B[:, 0] if x_major else B[:, 1]
        taps = min(max(math.ceil(major - 1e-9), 1), K_MAX_WARP_TAPS)
        L.update(stretched=True, A=A, B=B, taps=taps, step=d / taps)
    by_size = max_levels(*raw)
    target = radius * m * 0.5
    ws = level_weights(mode, falloff, gain, target, q[4], by_size)
    wc = [level_weights(mode, falloff, gain, target * min(max(k, 0.0), 8.0), q[4], by_size) for k in rgb_radius]
    n = max([len(ws)] + [len(v) for v in wc])
    align = max(2, 1 << (n - 1))
    work = (-(-raw[0] // align) * align, -(-raw[1] // align) * align)
    if L["stretched"]:
        origin = (work[0] // 2, work[1] // 2)
    else:
        origin = (cw * 0.5 + (work[0] - cw) // 2, ch * 0.5 + (work[1] - ch) // 2)
    start = min(max(downsample, 0), n - 1)
    for v in wc:
        v.extend([0.0] * (n - len(v)))
        for i in range(start):
            v[start] += v[i]
            v[i] = 0.0
    real_last = max(math.log2(max(target, 1e-9) / q[4]), 1e-6)
    wrgb, lpos = [], []
    for i in range(n):
        lpos.append(min(max(i / real_last, 0.0), 1.0))
        col = np.ones(3)
        if tint and tint["mode"] in (1, 4):
            c = np.array(tint["color"], float) if tint["mode"] == 1 else sample_gradient(tint["gradient"], min(max(i / real_last, 0), 1))
            col = 1 + (c - 1) * min(max(tint.get("strength", 1.0), 0), 1)
        wrgb.append(np.array([wc[0][i], wc[1][i], wc[2][i]]) * col)
    L.update(work=work, origin=origin, weights=wrgb, start=start, level_pos=lpos)
    return L


def glow_plan(radius, w, h, expand=True, falloff=2.0, mode=0, aspect=1.0, angle=0.0, quality=1, downsample=0,
              streak=False, streak_length=3.0, streak_thickness=0.35, streak_angle=0.0, rgb_radius=(1, 1, 1), tint=None):
    q = QUALITY[quality]
    slen = radius * streak_length if (streak and radius > 0) else 0.0
    margin = int(math.ceil(max(radius, slen) * K_TAIL)) if expand and radius > 0 else 0
    cw, ch = w + 2 * margin, h + 2 * margin
    plan = dict(margin=margin, canvas=(cw, ch), q=q, main=None, streak=None)
    if radius <= 0:
        return plan
    kx, ky = aspect_axes(aspect)
    plan["main"] = build_layer(radius, kx, ky, angle, mode, falloff, K_BASE_GAIN, downsample, cw, ch, q, rgb_radius, tint)
    if slen > 0:
        t = min(max(streak_thickness, 0.0), 1.0)
        sky = 2.0 ** (-1.0 - (K_STREAK_THIN_STOPS - 1.0) * (1.0 - t))
        # 細い筋ほど光が長く薄まるので、太さの平方根で明るさを補う
        L = build_layer(slen, 1.0, sky, streak_angle, 0, 2.0, K_STREAK_GAIN / math.sqrt(sky), 0, cw, ch, q)
        real = math.log2(max(slen * sky * 0.5, 1e-9) / q[4]) + 1.0
        a, b = K_STREAK_SMOOTH
        L["smooth"] = min(max((b - real) / (b - a), 0.0), 1.0)
        plan["streak"] = L
    return plan


def srgb_to_linear(c):
    c = np.maximum(c, 0.0)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    c = np.maximum(c, 0.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1.0 / 2.4) - 0.055)


def sample(img, px, py):
    """線形補間・範囲外は 0 (シェーダの lin_border と同じ)。px, py は画素座標 (中心が +0.5)"""
    return cv2.remap(img, (px - 0.5).astype(np.float32), (py - 0.5).astype(np.float32), cv2.INTER_LINEAR,
                     borderMode=cv2.BORDER_CONSTANT, borderValue=0)


def grid(dw, dh, sw, sh):
    x = (np.arange(dw, dtype=np.float32) + 0.5) * (sw / dw)
    y = (np.arange(dh, dtype=np.float32) + 0.5) * (sh / dh)
    return np.meshgrid(x, y)


def down(src, dw, dh, use13):
    sh, sw = src.shape[:2]
    gx, gy = grid(dw, dh, sw, sh)
    if not use13:
        return sample(src, gx, gy)
    taps = [((-2, -2), .03125), ((0, -2), .0625), ((2, -2), .03125), ((-2, 0), .0625), ((0, 0), .125),
            ((2, 0), .0625), ((-2, 2), .03125), ((0, 2), .0625), ((2, 2), .03125), ((-1, -1), .125),
            ((1, -1), .125), ((-1, 1), .125), ((1, 1), .125)]
    out = np.zeros((dh, dw, 3), np.float32)
    for (ox, oy), w in taps:
        out += sample(src, gx + ox, gy + oy) * w
    return out


def soft_threshold(br, t, soft):
    k = max(t * min(max(soft, 0), 1), 1e-5)
    rq = np.clip(br - t + k, 0, 2 * k) ** 2 / (4 * k + 1e-5)
    return np.maximum(rq, br - t) / np.maximum(br, 1e-5)


def warp_sample(canvas0, cw, ch, L, extra_t=0.0, soft=0.25):
    ww, wh = L["work"]
    ox, oy = L["origin"]
    ux, uy = np.meshgrid(np.arange(ww, dtype=np.float32) + 0.5 - ox, np.arange(wh, dtype=np.float32) + 0.5 - oy)
    B = L["B"]
    x = B[0, 0] * ux + B[0, 1] * uy + cw / 2
    y = B[1, 0] * ux + B[1, 1] * uy + ch / 2
    out = np.zeros((wh, ww, 3), np.float32)
    sm = L.get("smooth", 0.0)  # なめらかに作る筋 (1.8.1): 4 画素分を、箱と 3 次 B スプラインを混ぜた重みで読む
    n = L["taps"] * (4 if sm > 0 else 1)
    for k in range(n):
        o = k - (n - 1) / 2
        d = abs(o) / L["taps"]
        wt = 4 * ((1 - sm) * (d < 0.5) + sm * float(bspline(d))) if sm > 0 else 1.0
        xs, ys = x + L["step"][0] * o, y + L["step"][1] * o
        c = sample(canvas0, xs, ys)
        if extra_t > 0:
            t_lin = float(srgb_to_linear(np.array(extra_t)))
            c = c * soft_threshold(c.max(axis=2, keepdims=True), t_lin, soft)
        out += c * np.float32(wt)
    return out / n


def blur(img, sigma, taps, sigma_x=None):
    k = np.array([math.exp(-n * n / (2 * sigma ** 2)) for n in range(-taps, taps + 1)], np.float32)
    k /= k.sum()
    sx = sigma_x or sigma
    kx = np.array([math.exp(-n * n / (2 * sx ** 2)) for n in range(-taps, taps + 1)], np.float32)
    kx /= kx.sum()
    img = cv2.filter2D(img, -1, kx.reshape(1, -1), borderType=cv2.BORDER_CONSTANT)
    return cv2.filter2D(img, -1, k.reshape(-1, 1), borderType=cv2.BORDER_CONSTANT)


def tent_up(small, dw, dh, tent=True):
    sh, sw = small.shape[:2]
    gx, gy = grid(dw, dh, sw, sh)
    if not tent:
        return sample(small, gx, gy)
    out = np.zeros((dh, dw, 3), np.float32)
    for oy, wy in ((-1, 1), (0, 2), (1, 1)):
        for ox, wx in ((-1, 1), (0, 2), (1, 1)):
            out += sample(small, gx + ox, gy + oy) * (wx * wy / 16.0)
    return out


def shift_level(img, L, pos, shift):
    """色収差 (ずらし): この段の R を -ずれ、B を +ずれ の位置から読む (ずれ = 全体 × 段の位置)"""
    h, w = img.shape[:2]
    ww, wh = L["work"]
    gx, gy = np.meshgrid((np.arange(w, dtype=np.float32) + 0.5) / w, (np.arange(h, dtype=np.float32) + 0.5) / h)
    if shift[0] == "parallel":
        A = L["A"]
        du = pos * (A[0, 0] * shift[1] + A[0, 1] * shift[2]) / ww
        dv = pos * (A[1, 0] * shift[1] + A[1, 1] * shift[2]) / wh
        du, dv = np.full_like(gx, du), np.full_like(gy, dv)
    else:
        ou, ov = L["origin"][0] / ww, L["origin"][1] / wh
        du, dv = (gx - ou) * shift[1] * pos, (gy - ov) * shift[1] * pos
    r = sample(img, (gx - du) * w, (gy - dv) * h)[..., 0]
    b = sample(img, (gx + du) * w, (gy + dv) * h)[..., 2]
    return np.stack([r, img[..., 1], b], axis=-1)


def run_layer(l0, cw, ch, L, q, extra_t=0.0, soft=0.25, shift=None):
    w0 = warp_sample(l0, cw, ch, L, extra_t, soft)
    n = len(L["weights"])
    sizes = pyramid_sizes(*L["work"], n)
    levels = [w0]
    for i in range(1, n):
        levels.append(down(levels[-1], *sizes[i], q[2]))
    acc = None
    wide = None
    for i in range(n - 1, L["start"] - 1, -1):
        sm = L.get("smooth", 0.0) if i == 0 else 0.0
        lv = blur(levels[i], q[0], q[1], smooth_sigma(q[0], q[1], sm) if sm > 0 else None)
        if shift and L["level_pos"][i] > 0:
            lv = shift_level(lv, L, L["level_pos"][i], shift)
        s_ = lv * np.asarray(L["weights"][i], np.float32)
        if acc is not None:
            s_ = s_ + tent_up(acc, *sizes[i], q[3])
        acc = s_
        if i == max(L["start"], n - 3):
            wide = acc
    run_layer.wide = wide
    return acc


def read_layer(acc, cw, ch, L, blocky=False):
    return read_layer_at(acc, cw, ch, L, blocky, 0.0, 0.0)


def read_layer_at(acc, cw, ch, L, blocky, dx, dy):
    ww, wh = L["work"]
    ox, oy = L["origin"]
    A = L["A"]
    xx, yy = np.meshgrid(np.arange(cw, dtype=np.float32) + 0.5 - cw / 2, np.arange(ch, dtype=np.float32) + 0.5 - ch / 2)
    xx, yy = xx + dx, yy + dy
    u = A[0, 0] * xx + A[0, 1] * yy + ox
    v = A[1, 0] * xx + A[1, 1] * yy + oy
    gh, gw = acc.shape[:2]
    px, py = u * (gw / ww), v * (gh / wh)
    if blocky:
        return cv2.remap(acc, np.floor(px).astype(np.float32), np.floor(py).astype(np.float32), cv2.INTER_NEAREST,
                         borderMode=cv2.BORDER_CONSTANT, borderValue=0)
    sm = L.get("smooth", 0.0)
    if sm > 0:  # なめらかに作る筋 (1.8.1): 横だけ、線形補間と 3 次 B スプラインを混ぜて拡大する
        i = np.floor(px - 0.5)
        f = px - 0.5 - i
        out = np.zeros((ch, cw, 3), np.float32)
        for n in range(-1, 3):
            d = np.abs(n - f)
            wt = (1 - sm) * np.maximum(1 - d, 0) + sm * bspline(d)
            out += sample(acc, i + n + 0.5, py) * wt[..., None].astype(np.float32)
        return out
    return sample(acc, px, py)


def srgb8_to_linear(c):
    return [float(srgb_to_linear(np.array(v / 255.0))) for v in c]


def agx(x):
    """AgX の近似 (glow.hlsl の agx と同じ。Benjamin Wrensch の Minimal AgX Implementation、MIT License)"""
    m = np.array([[0.842479062253094, 0.0784335999999992, 0.0792237451477643],
                  [0.0423282422610123, 0.878468636469772, 0.0791661274605434],
                  [0.0423756549057051, 0.0784336, 0.879142973793104]])
    o = np.array([[1.19687900512017, -0.0980208811401368, -0.0990297440797205],
                  [-0.0528968517574562, 1.15190312990417, -0.0989611768448433],
                  [-0.0529716355144438, -0.0980434501171241, 1.15107367264116]])
    c = np.clip((np.log2(np.maximum(x @ m.T, 1e-10)) + 12.47393) / 16.5, 0, 1)
    c = 15.5 * c**6 - 40.14 * c**5 + 31.96 * c**4 - 6.868 * c**3 + 0.4298 * c**2 + 0.1191 * c - 0.00232
    return np.maximum(c @ o.T, 0) ** 2.2


def tonemap_fn(x, mode, strength=1.0):
    x = np.maximum(x, 0)
    if mode == 4:  # ラインハルト (4〜8 は 1.9.0)
        return x / (1 + x)
    if mode == 5:  # ラインハルト 2 (4.0 が白)
        return np.clip(x * (1 + x / 16) / (1 + x), 0, 1)
    if mode == 6:  # ハブル (Uncharted 2、白 11.2)
        f = lambda v: (v * (0.15 * v + 0.05) + 0.004) / (v * (0.15 * v + 0.5) + 0.06) - 0.02 / 0.3
        return np.clip(f(2 * x) / f(11.2), 0, 1)
    if mode == 7:
        return agx(x)
    if mode == 8:  # 彩度を抑える (強さは、抜く量に掛かる)
        l = luma(x)
        return x + (l - x) * np.clip(l, 0, 1) * strength
    if mode == 1:
        k = 0.8
        return np.where(x <= k, x, k + (1 - k) * (1 - np.exp(-(x - k) / (1 - k))))
    if mode == 2:
        return np.clip((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0, 1)
    l = luma(x)
    kc = 0.6
    lt = np.where(l <= kc, l, kc + (1 - kc) * (1 - np.exp(-(l - kc) / (1 - kc))))
    c = x * np.where(l > 1e-6, lt / np.maximum(l, 1e-6), 1.0)
    w = np.clip((l - 0.8) / 2.0, 0, 1)
    return c + (lt - c) * w


def hash12(px, py):
    p3 = np.stack([px, py, px], -1) * 0.1031
    p3 = p3 - np.floor(p3)
    d = (p3 * (p3[..., [1, 2, 0]] + 33.33)).sum(-1, keepdims=True)
    p3 = p3 + d
    v = (p3[..., 0] + p3[..., 1]) * p3[..., 2]
    return v - np.floor(v)


def procedural_dirt(x, y, size, seed):
    v = np.zeros_like(x)
    cell = max(size, 4.0)
    for k in range(3):
        gx, gy = np.floor(x / cell), np.floor(y / cell)
        fx, fy = x / cell - gx, y / cell - gy
        kx, ky = gx + seed * 17.13 + k * 101.7, gy + seed * 3.71 - k * 57.3
        on = hash12(kx, ky) < 0.45
        cx, cy = 0.2 + 0.6 * hash12(kx + 11.1, ky + 11.1), 0.2 + 0.6 * hash12(kx + 23.7, ky + 23.7)
        r = 0.12 + 0.18 * hash12(kx + 5.3, ky + 5.3)
        soft = 0.3 + 0.6 * hash12(kx + 7.9, ky + 7.9)
        dist = np.hypot(fx - cx, fy - cy)
        e0, e1 = r * (1 - soft), r
        t = np.clip((dist - e0) / np.maximum(e1 - e0, 1e-6), 0, 1)
        sm = t * t * (3 - 2 * t)
        v += np.where(on, (0.25 + 0.75 * hash12(kx + 3.1, ky + 3.1)) * (1 - sm), 0)
        cell *= 0.5
    qx, qy = x / (size * 3) + seed, y / (size * 3) + seed
    ix, iy = np.floor(qx), np.floor(qy)
    fx, fy = qx - ix, qy - iy
    wx, wy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)
    a, b = hash12(ix, iy), hash12(ix + 1, iy)
    c, d = hash12(ix, iy + 1), hash12(ix + 1, iy + 1)
    n = (a + (b - a) * wx) * (1 - wy) + (c + (d - c) * wx) * wy
    return np.clip(v * 0.8 + n * 0.25, 0, 1)


def luma(c):
    return c[..., 0:1] * 0.2126 + c[..., 1:2] * 0.7152 + c[..., 2:3] * 0.0722


def run(src_premul_srgb, radius, exposure=0.0, threshold=0.0, soft=0.25, glow_only=False, blocky=False,
        streak_strength=0.0, streak_color=(0x4a, 0x8c, 0xff), streak_threshold=0.5, threshold_mode=0, sat_bias=0.0,
        gamma_off=False, mask=None, mask_luma=False, mask_invert=False, ca_mode=0, ca_strength=30.0, ca_shift=10.0,
        ca_angle=0.0,
        tint_mode=0, tint_color=(0xff, 0x9a, 0x3c), tint_gradient=None, tint_strength=1.0,
        blend=0, view=0, source_opacity=1.0, unmult=True, tonemap=0, tonemap_strength=1.0, ibg=None, ibg_mode=1, ibg_fit=1,
        dirt_mode=0, dirt_strength=1.0, dirt_scale=1.0, dirt_seed=0, dirt_image=None, dirt_inherit=1.0, dirt_exposure=0.0,
        dirt_gamma=1.0, dirt_repeat=False, **plan_kw):
    tint = None
    tcol = srgb8_to_linear(tint_color)
    if tint_mode == 1:
        tint = dict(mode=1, color=tcol, strength=tint_strength)
    elif tint_mode == 4:
        grad = tint_gradient or [(0.0, (255, 255, 255)), (0.5, (255, 0xb0, 0x40)), (1.0, (255, 0x30, 0x10))]
        tint = dict(mode=4, gradient=[(p_, srgb8_to_linear(c_)) for p_, c_ in grad], strength=tint_strength)
    plan_kw["tint"] = tint
    if ca_mode == 1:
        a = ca_strength / 100.0
        rr = list(plan_kw.get("rgb_radius", (1, 1, 1)))
        plan_kw["rgb_radius"] = (rr[0] * (1 + a), rr[1], rr[2] / (1 + a))
    h, w = src_premul_srgb.shape[:2]
    plan = glow_plan(radius, w, h, **plan_kw)
    margin, (cw, ch), q = plan["margin"], plan["canvas"], plan["q"]
    base = np.zeros((ch, cw, 4), np.float32)
    base[margin:margin + h, margin:margin + w] = src_premul_srgb
    a = base[..., 3:4]
    straight = np.where(a > 1e-6, np.maximum(base[..., :3], 0) / np.maximum(a, 1e-6), 0.0)
    lin = np.where(a > 1e-6, srgb_to_linear(straight) * a, 0.0).astype(np.float32)
    mx = straight.max(axis=2, keepdims=True)
    sat = np.where(mx > 1e-6, (mx - straight.min(axis=2, keepdims=True)) / np.maximum(mx, 1e-6), 0.0)
    bias = 2.0 ** (sat_bias * (2 * sat - 1))
    if threshold_mode == 2:
        contrib = soft_threshold(straight * bias, threshold, soft)
    else:
        br = (luma(straight) if threshold_mode == 1 else mx) * bias
        contrib = soft_threshold(br, threshold, soft)
    if mask is not None:
        # 中央に合わせて置く (make_mask_map の既定)
        mh, mw = mask.shape[:2]
        xx, yy = np.meshgrid(np.arange(cw, dtype=np.float32) + 0.5 - cw / 2 + mw / 2,
                             np.arange(ch, dtype=np.float32) + 0.5 - ch / 2 + mh / 2)
        mv = sample(mask, xx, yy)
        v = np.clip(luma(mv) if mask_luma else mv[..., 3:4], 0, 1)
        contrib = contrib * ((1 - v) if mask_invert else v)
    light = (np.maximum(base[..., :3], 0) if gamma_off else lin) * contrib
    if ibg is not None:
        # 画像ベースグロー (全体を覆う / 中央に等倍)
        ih, iw = ibg.shape[:2]
        k = max(cw / iw, ch / ih) if ibg_fit == 1 else 1.0
        xx, yy = np.meshgrid((np.arange(cw, dtype=np.float32) + 0.5 - cw / 2) / k + iw / 2,
                             (np.arange(ch, dtype=np.float32) + 0.5 - ch / 2) / k + ih / 2)
        im = sample(ibg, xx, yy)
        ia = im[..., 3:4]
        ist = np.where(ia > 1e-6, np.maximum(im[..., :3], 0) / np.maximum(ia, 1e-6), 0.0)
        il = srgb_to_linear(ist) * ia
        if ibg_mode == 2:
            light = light * il
        else:
            imx = ist.max(axis=2, keepdims=True)
            ilight = il * soft_threshold(imx, threshold, soft)
            light = ilight if ibg_mode == 1 else light + ilight
    l0 = light.astype(np.float32)

    shift = None
    if ca_mode in (2, 3) and ca_shift > 0:
        if ca_mode == 3:
            th = math.radians(ca_angle)
            shift = ("parallel", ca_shift * math.cos(th), ca_shift * math.sin(th))
        else:
            shift = ("radial", ca_shift / max(0.5 * math.hypot(w, h), 1.0))
    glow = np.zeros((ch, cw, 3), np.float32)
    if plan["main"]:
        L = plan["main"]
        glow += read_layer(run_layer(l0, cw, ch, L, q, shift=shift), cw, ch, L, blocky) * (2.0 ** exposure)
        wide_tex = run_layer.wide
        if tint_mode in (2, 3, 5):
            tl = np.array(tcol, np.float32)
            if tint_mode == 2:
                g = linear_to_srgb(glow)
                c = linear_to_srgb(tl)
                t = srgb_to_linear(np.where(g < 0.5, 2 * g * c, 1 - 2 * (1 - g) * (1 - c)))
            elif tint_mode == 5:  # ソフトライト (1.9.0)。1 を超える分はそのまま足す
                g, c = linear_to_srgb(glow), np.clip(linear_to_srgb(tl), 0, 1)
                m = np.minimum(g, 1)
                d = np.where(m <= 0.25, ((16 * m - 12) * m + 4) * m, np.sqrt(np.maximum(m, 0)))
                r = np.where(c <= 0.5, m - (1 - 2 * c) * m * (1 - m), m + (2 * c - 1) * (d - m))
                t = srgb_to_linear(r + (g - m))
            else:
                t = tl * (luma(glow) / max(float(luma(tl[None, None, :])[0, 0, 0]), 1e-5))
            glow = glow + (t - glow) * min(max(tint_strength, 0), 1)
    if plan["streak"]:
        L = plan["streak"]
        col = np.array(srgb8_to_linear(streak_color), np.float32) * (2.0 ** (streak_strength + exposure))
        glow += read_layer(run_layer(l0, cw, ch, L, q, streak_threshold, soft, shift), cw, ch, L) * col
    if dirt_mode and plan["main"]:
        wide = read_layer(wide_tex, cw, ch, plan["main"]) * (2.0 ** exposure)
        xx, yy = np.meshgrid(np.arange(cw, dtype=np.float64) + 0.5 - cw / 2, np.arange(ch, dtype=np.float64) + 0.5 - ch / 2)
        if dirt_mode == 1:
            d = procedural_dirt(xx, yy, min(cw, ch) * 0.25 * dirt_scale, dirt_seed)[..., None].astype(np.float32)
        else:
            dh, dw = dirt_image.shape[:2]
            k = max(cw / dw, ch / dh) * dirt_scale
            ix, iy = xx / k + dw / 2, yy / k + dh / 2
            if dirt_repeat:  # 端を鏡のように折り返して繰り返す (1.9.0)
                fold = lambda v, n: np.clip((1 - np.abs((v / n * 0.5) % 1 * 2 - 1)) * n, 0.5, n - 0.5)
                ix, iy = fold(ix, dw), fold(iy, dh)
            im = sample(dirt_image, ix.astype(np.float32), iy.astype(np.float32))
            d = srgb_to_linear(np.maximum(im[..., :3], 0))
        # 汚れが出る範囲 (1.9.0): 光の色に染める (1 = 光の色ごと、0 = 明るさだけ)、露出とガンマ
        wide = luma(wide) + (wide - luma(wide)) * dirt_inherit
        if dirt_exposure != 0.0 or dirt_gamma != 1.0:
            wide = np.maximum(wide * 2.0**dirt_exposure, 0) ** (1 / dirt_gamma)
        glow = glow + wide * d * dirt_strength
    if view == 2:  # グローの入力
        e = l0 if gamma_off else linear_to_srgb(l0)
        return np.concatenate([e, np.clip(e.max(axis=2, keepdims=True), 0, 1)], axis=2)
    glow_only = glow_only or view == 1
    b = base * source_opacity
    enc = (lambda v: v) if gamma_off else linear_to_srgb

    def tone(x):
        """リニアの光 → トーンマッピングした表示の値。強さ (1.9.0) は、かける前 (1 で切った値) と後を混ぜる"""
        if not tonemap:
            return enc(x)
        t = enc(tonemap_fn(x, tonemap, tonemap_strength))
        return t if tonemap == 8 or tonemap_strength >= 1 else np.minimum(enc(x), 1) * (1 - tonemap_strength) + t * tonemap_strength

    if glow_only:
        e = tone(glow)
    elif blend == 0:
        # 元画像は「黒の上に重ねた見た目」(乗算済みの sRGB の値そのもの) をリニアにして光を足す。
        # 縁 (半透明) でも、内側と外側の間の明るさになる (S6.1 の修正)
        sl = np.maximum(b[..., :3], 0) if gamma_off else srgb_to_linear(np.maximum(b[..., :3], 0))
        e = b[..., :3] + (tone(sl + glow) - tone(sl))
    else:
        g = tone(glow)
        e = b[..., :3] + np.clip(g, 0, 1) * (1 - np.clip(b[..., :3], 0, 1)) if blend == 1 else np.maximum(b[..., :3], g)
    ea = np.clip(e.max(axis=2, keepdims=True), 0, 1)
    if unmult:
        a_out = ea if glow_only else np.maximum(b[..., 3:4], ea)
    else:
        a_out = np.zeros_like(ea) if glow_only else b[..., 3:4]
    return np.concatenate([e, a_out], axis=2)


def text_object(text, color, size=72):
    font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", size)
    l, t, r, b = font.getbbox(text)
    img = Image.new("L", (r - l + 8, b - t + 8), 0)
    ImageDraw.Draw(img).text((4 - l, 4 - t), text, font=font, fill=255)
    a = np.asarray(img, np.float32)[..., None] / 255.0
    rgb = np.array(color, np.float32)[None, None, :] / 255.0
    return np.concatenate([rgb * a, a], axis=2)  # sRGB の乗算済みα


def colors_object():
    """色の帯: 白・灰色・純色 (赤・緑・青)・パステル。しきい値の種類と彩度の偏りの見本用"""
    cols = [(255, 255, 255), (150, 150, 150), (255, 40, 40), (40, 255, 40), (40, 80, 255), (255, 190, 190), (190, 255, 255)]
    w, h = 70, 120
    img = np.zeros((h, w * len(cols) + 10 * (len(cols) - 1), 4), np.float32)
    for i, c in enumerate(cols):
        x0 = i * (w + 10)
        img[:, x0:x0 + w, :3] = np.array(c, np.float32) / 255.0
        img[:, x0:x0 + w, 3] = 1.0
    return img


def rainbow_image():
    """画像ベースグローの見本用: 横に虹色、縦に明暗の帯"""
    w, h = 320, 180
    x = np.linspace(0, 1, w)[None, :]
    y = np.linspace(0, 1, h)[:, None]
    hue = x * 6.0
    r = np.clip(np.abs(hue - 3) - 1, 0, 1)
    g = np.clip(2 - np.abs(hue - 2), 0, 1)
    b = np.clip(2 - np.abs(hue - 4), 0, 1)
    bands = 0.35 + 0.65 * (np.sin(y * 18) * 0.5 + 0.5)
    img = np.stack([r * bands, g * bands, b * bands, np.ones_like(r * bands)], -1).astype(np.float32)
    return img


def circle_mask(size):
    yy, xx = np.mgrid[0:size, 0:size]
    a = np.clip(size * 0.45 - np.hypot(xx - size / 2 + 0.5, yy - size / 2 + 0.5), 0, 1)[..., None].astype(np.float32)
    return np.concatenate([a, a, a, a], axis=2)


def lights_object():
    """夜景の街灯のような小さな光の点 (アナモルフィックの見本用)"""
    w, h = 600, 160
    img = np.zeros((h, w, 4), np.float32)
    yy, xx = np.mgrid[0:h, 0:w]
    rng = np.random.default_rng(3)
    for _ in range(9):
        cx, cy, r = rng.uniform(40, w - 40), rng.uniform(30, h - 30), rng.uniform(3, 7)
        col = np.array([1.0, rng.uniform(0.75, 1.0), rng.uniform(0.5, 0.9)], np.float32)
        a = np.clip(r + 0.5 - np.hypot(xx - cx, yy - cy), 0, 1)[..., None]
        img[..., :3] = img[..., :3] * (1 - a) + col * a
        img[..., 3:4] = img[..., 3:4] * (1 - a) + a
    return img


def over(fg, bg_color, out_w, out_h):
    """本体と同じく sRGB の乗算済みαで背景に重ねる (中央に置く)"""
    bg = np.ones((out_h, out_w, 3), np.float32) * (np.array(bg_color, np.float32) / 255.0)
    fh, fw = fg.shape[:2]
    y0, x0 = (out_h - fh) // 2, (out_w - fw) // 2
    ys, xs = max(0, -y0), max(0, -x0)
    ye, xe = min(fh, out_h - y0), min(fw, out_w - x0)
    region = bg[y0 + ys:y0 + ye, x0 + xs:x0 + xe]
    f = fg[ys:ye, xs:xe]
    bg[y0 + ys:y0 + ye, x0 + xs:x0 + xe] = f[..., :3] + region * (1 - f[..., 3:4])
    return np.clip(bg, 0, 1)


def main(out_path):
    cases = [
        ("lights, no dirt", dict(radius=150, obj="lights", exposure=1)),
        ("lights, lens dirt (procedural, strength 3)", dict(radius=150, obj="lights", exposure=1, dirt_mode=1, dirt_strength=3)),
        ("lights, lens dirt seed 7, scale 50%", dict(radius=150, obj="lights", exposure=1, dirt_mode=1, dirt_strength=3, dirt_seed=7, dirt_scale=0.5)),
        ("text, lens dirt (procedural, strength 4)", dict(radius=150, dirt_mode=1, dirt_strength=4)),
        ("image based glow: replace (gradient image)", dict(radius=100, ibg="rainbow", ibg_mode=1)),
        ("image based glow: multiply (text x gradient)", dict(radius=100, obj="white", ibg="rainbow", ibg_mode=2)),
        ("image based glow: add", dict(radius=100, ibg="rainbow", ibg_mode=3, threshold=0.5)),
        ("view: glow input, IBG multiply", dict(radius=100, obj="white", ibg="rainbow", ibg_mode=2, view=2)),
        ("tonemap: AgX", dict(radius=100, exposure=2, tonemap=7)),
        ("tonemap: Hable 50%", dict(radius=100, exposure=2, tonemap=6, tonemap_strength=0.5)),
        ("tint: soft light", dict(radius=100, exposure=1, tint_mode=5)),
        ("lens dirt keeps the image color (inherit 0%), repeat", dict(radius=150, obj="lights", exposure=1, dirt_mode=2, dirt_image="rainbow",
                                                                     dirt_strength=2, dirt_inherit=0.0, dirt_scale=0.4, dirt_repeat=True)),
    ]
    objs = {"text": text_object("DeepGlow", (0, 200, 255)), "lights": lights_object(), "colors": colors_object(),
            "white": text_object("DeepGlow", (255, 255, 255))}
    masks = {"circle": circle_mask(260)}
    images = {"rainbow": rainbow_image()}
    tiles = []
    for label, kw in cases:
        obj = objs[kw.pop("obj", "text")]
        bg = kw.pop("bg", (12, 12, 20))
        if "mask" in kw:
            kw["mask"] = masks[kw["mask"]]
        if "ibg" in kw:
            kw["ibg"] = images[kw["ibg"]]
        if "dirt_image" in kw:
            kw["dirt_image"] = images[kw["dirt_image"]]
        res = run(obj, **kw)
        tile = over(res, bg, 720, 300)
        img = Image.fromarray((tile * 255 + 0.5).astype(np.uint8))
        ImageDraw.Draw(img).text((10, 8), label, fill=(200, 200, 200),
                                 font=ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 18))
        tiles.append(img)
        print(f"{label}: 最大 {res[..., :3].max():.3f} 大きさ {res.shape[1]}x{res.shape[0]}")
    rows = (len(tiles) + 1) // 2
    sheet = Image.new("RGB", (720 * 2, 300 * rows))
    for i, t in enumerate(tiles):
        sheet.paste(t, ((i % 2) * 720, (i // 2) * 300))
    sheet.save(out_path)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "glow_preview.png")
