"""絞りの形の画像の見本 (docs/形の見本/*.png) を作る。白い形・背景は透明、512x512。

使い方: python3 tools/make_shape_samples.py
"""
import os
import numpy as np
from PIL import Image

SIZE, SS = 512, 4
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'docs', '形の見本')


def grid():
    c = (np.arange(SIZE * SS) + 0.5) / (SIZE * SS) * 2 - 1
    x, y = np.meshgrid(c, c)
    return x, -y  # y は上向き


def heart(x, y):
    X, Y = x * 1.27, y * 1.27 + 0.12
    return (X * X + Y * Y - 1) ** 3 - X * X * Y ** 3 < 0


def star(x, y, n=5, r=0.95, inner=0.42):
    u = np.abs((np.arctan2(y, x) - np.pi / 2) / (2 * np.pi / n) % 1 * 2 - 1)  # 1 = 角、0 = 谷
    a, phi, q = np.pi / n, (1 - u) * np.pi / n, r * inner
    return np.hypot(x, y) < r * q * np.sin(a) / (r * np.sin(phi) + q * np.sin(a - phi))


def ring(x, y):
    r = np.hypot(x, y)
    return (r < 0.92) & (r > 0.6)


def moon(x, y):
    return (np.hypot(x + 0.05, y) < 0.9) & (np.hypot(x - 0.36, y - 0.16) > 0.74)


def snow(x, y):
    out = np.zeros(x.shape, bool)
    for k in range(6):
        a = np.pi / 2 + k * np.pi / 3
        u, v = x * np.cos(a) + y * np.sin(a), np.abs(-x * np.sin(a) + y * np.cos(a))
        out |= (u > 0) & (u < 0.94) & (v < 0.055)
        for at, ln in ((0.42, 0.26), (0.66, 0.2)):  # 枝 (60 度)
            p, q = u - at, v
            t = p * np.cos(np.pi / 3) + q * np.sin(np.pi / 3)
            d = np.abs(-p * np.sin(np.pi / 3) + q * np.cos(np.pi / 3))
            out |= (t > 0) & (t < ln) & (d < 0.05)
    return out


if __name__ == '__main__':
    os.makedirs(OUT, exist_ok=True)
    x, y = grid()
    for name, fn in {'ハート': heart, '星': star, '輪': ring, '月': moon, '雪': snow}.items():
        a = fn(x, y).reshape(SIZE, SS, SIZE, SS).mean((1, 3))
        img = np.full((SIZE, SIZE, 4), 255, np.uint8)
        img[..., 3] = np.round(a * 255)
        Image.fromarray(img).save(os.path.join(OUT, name + '.png'))
        print(name)
