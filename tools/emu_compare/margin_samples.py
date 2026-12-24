"""1.8.2 の余白の決め方の見本 (前の版と並べた画像) を、本物のシェーダを疑似 GPU (lavapipe) で動かして作る。

使い方: LUMINA_ORIG=1.8.1 の .auf2 LUMINA_NEW=... python3 margin_samples.py 出力.png
左が ORIG、右が NEW。どれもオブジェクトに掛けた場合で、黒の上に置いた見た目。
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
from streak_samples import FONT, text
import replay

CW, CH = 860, 500


def square(role, w, h):
    return np.ones((h, w, 4), np.float16)


ROWS = [
    ('文字・半径 30・露出 2・半径の倍率 R 3', {'半径': 30.0, '露出': 2.0, '半径の倍率R': 3.0}, text, 380, 140),
    ('文字・半径 40・露出 1・色収差 (ずらし・放射状) 80px', {'半径': 40.0, '色収差': 2, '色収差のずれ': 80.0, '露出': 1.0}, text, 380, 140),
    ('文字・半径 15・光条の強さ 6', {'半径': 15.0, '光条::有効': 1, '光条::強さ': 6.0}, text, 380, 140),
    ('図形・半径 40・露出 1・減衰 0.5', {'半径': 40.0, '減衰': 0.5, '露出': 1.0}, square, 160, 160),
]


def cell(emu, settings, content, w, h):
    emu.tracing = True
    emu.trace = []
    emu.run_frame(settings, w=w, h=h, is_filter=False)
    img = (np.clip(replay.replay(emu, content=content)[..., :3], 0, 1) * 255 + 0.5).astype(np.uint8)
    out = Image.new('RGB', (CW, CH))
    out.paste(Image.fromarray(img), ((CW - img.shape[1]) // 2, (CH - img.shape[0]) // 2))
    return out


def main(path):
    emus = [Emu(os.environ['LUMINA_ORIG']), Emu(os.environ['LUMINA_NEW'])]
    for e in emus:
        e.init()
    sheet = Image.new('RGB', (CW * 2 + 20, 60 + (CH + 44) * len(ROWS)), (28, 28, 32))
    d = ImageDraw.Draw(sheet)
    for i, name in enumerate(('1.8.1 まで', '1.8.2')):
        d.text((CW * (i + 0.5) + 20 * i, 30), name, font=FONT(28), fill=(255, 255, 255), anchor='mm')
    y = 60
    for label, settings, content, w, h in ROWS:
        d.text((10, y + 22), label, font=FONT(22), fill=(220, 220, 220), anchor='lm')
        for i, e in enumerate(emus):
            sheet.paste(cell(e, settings, content, w, h), ((CW + 20) * i, y + 44))
        y += CH + 44
    sheet.save(path)


if __name__ == '__main__':
    main(sys.argv[1])
