"""1.8.1 の「筋をなめらかに作る」の見本 (前の版と並べた画像) を、本物のシェーダを疑似 GPU (lavapipe) で動かして作る。

使い方: LUMINA_ORIG=1.8.0 の .auf2 LUMINA_NEW=... python3 streak_samples.py 出力.png
左が ORIG、右が NEW。どれもオブジェクトに掛けた場合 (余白で切れる所も見える)。
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay

FONT = lambda size: ImageFont.truetype('/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf', size)
CW, CH = 640, 390


def circle(role, w, h):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    m = np.clip(w / 2 - np.hypot(x + 0.5 - w / 2, y + 0.5 - h / 2) + 0.5, 0, 1)
    return np.stack([m * 0, m, m, m], -1).astype(np.float16)


def text(role, w, h):
    im = Image.new('L', (w, h), 0)
    ImageDraw.Draw(im).text((w / 2, h / 2), '光 Glow', font=FONT(100), fill=255, anchor='mm')
    return np.repeat(np.asarray(im, np.float32)[..., None] / 255, 4, -1).astype(np.float16)


ROWS = [
    ('円・半径 15・強さ 10 (送ってもらった画像に近い設定)', {'半径': 15.0, '筋::強さ': 10.0, '筋::色の種類': 1}, circle, 300, 300),
    ('円・半径 8・強さ 10・「指定の色」', {'半径': 8.0, '筋::強さ': 10.0}, circle, 300, 300),
    ('円・半径 8・強さ 3', {'半径': 8.0, '筋::強さ': 3.0}, circle, 300, 300),
    ('文字・半径 10・強さ 5・角度 15', {'半径': 10.0, '筋::強さ': 5.0, '筋::角度': 15.0}, text, 380, 140),
    ('文字・半径 10・強さ 0 (初期値)', {'半径': 10.0, '筋::強さ': 0.0}, text, 380, 140),
]


def cell(emu, settings, content, w, h):
    emu.tracing = True
    emu.trace = []
    emu.run_frame({**settings, '筋::有効': 1}, w=w, h=h, is_filter=False)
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
    for i, name in enumerate(('1.8.0 まで', '1.8.1')):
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
