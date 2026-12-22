"""1.5.0 の絞り (アイリス) の見本画像を、本物のシェーダ (.auf2 の中の HLSL) を疑似 GPU (lavapipe) で動かして作る。

使い方: LUMINA_NEW=... python3 iris_samples.py 出力.png
       LUMINA_NEW=... IRIS_SET=edge python3 iris_samples.py 出力.png   (1.5.1 の輪郭のくっきりの見本)
       LUMINA_NEW=... IRIS_SET=shape python3 iris_samples.py 出力.png  (1.8.0 の画像の形の見本。docs/形の見本 の PNG を使う)
上から: 指数 (今までの見た目) / 絞り 6 枚 / 絞り 5 枚・回転 18° / 絞り 8 枚・丸み 50% / 絞り 3 枚 / 絞り 6 枚 + 色収差 (平行)。
左は光の点 (ボケのように形が見える)、右は文字のような線 (形はやわらかく出る)。
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
W, H = 480, 270
EXPOSURE = float(os.environ.get('IRIS_EXPOSURE', '3.5'))
FONT = '/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf'


def scene(kind):
    def content(role, w, h):
        y, x = np.mgrid[0:h, 0:w].astype(np.float32)
        rgb = np.zeros((h, w, 3), np.float32)
        a = np.zeros((h, w), np.float32)
        if kind == 'points':
            pts = [(0.18, 0.30, (1.0, 1.0, 1.0)), (0.50, 0.55, (1.0, 0.75, 0.35)), (0.80, 0.28, (0.45, 0.75, 1.0)),
                   (0.30, 0.78, (1.0, 0.45, 0.6)), (0.72, 0.80, (0.7, 1.0, 0.6))]
            for px, py, col in pts:
                m = np.clip(4.5 - np.hypot(x - px * w, y - py * h), 0, 1)
                rgb = rgb * (1 - m[..., None]) + np.array(col, np.float32) * m[..., None]
                a = np.maximum(a, m)
        else:
            img = Image.new('L', (w, h), 0)
            ImageDraw.Draw(img).text((w * 0.5, h * 0.5), '光', font=ImageFont.truetype(FONT, int(h * 0.42)), fill=255, anchor='mm')
            m = np.asarray(img, np.float32) / 255.0
            rgb = rgb * (1 - m[..., None]) + np.array((0.55, 0.85, 1.0), np.float32) * m[..., None]
            a = np.maximum(a, m)
        if role != 'src':
            return np.zeros((h, w, 4), np.float16)
        return np.concatenate([rgb * a[..., None], a[..., None]], -1).astype(np.float16)
    return content


ROWS = [
    ('指数 (今まで)', {'グロー::種類': 0}),
    ('絞り 6 枚', {'グロー::種類': 2}),
    ('絞り 5 枚・回転 18°', {'グロー::種類': 2, '絞り::羽根の数': 5.0, '絞り::回転': 18.0}),
    ('絞り 8 枚・丸み 50%', {'グロー::種類': 2, '絞り::羽根の数': 8.0, '絞り::丸み': 50.0}),
    ('絞り 3 枚', {'グロー::種類': 2, '絞り::羽根の数': 3.0}),
    ('絞り 6 枚・色収差 (平行)', {'グロー::種類': 2, '色収差': 3, '色収差のずれ': 6.0, '色収差の角度': 0.0}),
]

# 1.5.1: 輪郭のくっきり (0% が 1.5.0 と同じ見た目)
EDGE_ROWS = [
    ('くっきり 0% (今まで)', {'グロー::種類': 2}),
    ('くっきり 30%', {'グロー::種類': 2, '絞り::輪郭のくっきり': 30.0}),
    ('くっきり 60%', {'グロー::種類': 2, '絞り::輪郭のくっきり': 60.0}),
    ('くっきり 100%', {'グロー::種類': 2, '絞り::輪郭のくっきり': 100.0}),
    ('5 枚・回転 18°・100%', {'グロー::種類': 2, '絞り::羽根の数': 5.0, '絞り::回転': 18.0, '絞り::輪郭のくっきり': 100.0}),
    ('8 枚・丸み 50%・60%', {'グロー::種類': 2, '絞り::羽根の数': 8.0, '絞り::丸み': 50.0, '絞り::輪郭のくっきり': 60.0}),
]
if os.environ.get('IRIS_SET') == 'edge':
    ROWS = EDGE_ROWS

# 1.8.0: 画像の形 (docs/形の見本 の PNG を使う)
SHAPE_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'docs', '形の見本')
def _shape(name, **kw):
    s = {'グロー::種類': 2, '絞り::形': 1, '絞り::形の画像': name + '.png'}
    s.update({'絞り::' + k: v for k, v in kw.items()})
    return s
SHAPE_ROWS = [
    ('多角形 (今まで)', {'グロー::種類': 2}),
    ('ハート', _shape('ハート')),
    ('ハート・くっきり 60%', _shape('ハート', 輪郭のくっきり=60.0)),
    ('星・くっきり 60%', _shape('星', 輪郭のくっきり=60.0)),
    ('輪・くっきり 60%', _shape('輪', 輪郭のくっきり=60.0)),
    ('月・くっきり 60%', _shape('月', 輪郭のくっきり=60.0)),
    ('雪・くっきり 100%', _shape('雪', 輪郭のくっきり=100.0)),
]
if os.environ.get('IRIS_SET') == 'shape':
    ROWS = SHAPE_ROWS


def load_shape(name):
    im = np.asarray(Image.open(os.path.join(SHAPE_DIR, name)).convert('RGBA'), np.float32) / 255.0
    im = np.concatenate([im[..., :3] * im[..., 3:], im[..., 3:]], -1)
    return im.astype(np.float16)


def to8(img):
    return (np.clip(img[..., :3], 0, 1) * 255 + 0.5).astype(np.uint8)


def main(out):
    e = Emu(NEW)
    e.init()
    e.host_layers = {}
    e.map_content = lambda role, w, h: load_shape(role[len('res:image:'):])
    if ROWS is SHAPE_ROWS:
        for f in sorted(os.listdir(SHAPE_DIR)):
            e.image_sizes[f] = Image.open(os.path.join(SHAPE_DIR, f)).size
    base = {'半径': 110.0, '露出': EXPOSURE, '減衰': 2.0}
    label_w = 200
    sheet = Image.new('RGB', (label_w + 2 * W + 10, len(ROWS) * (H + 8)), (24, 24, 24))
    d = ImageDraw.Draw(sheet)
    font = ImageFont.truetype(FONT, 18)
    for r, (name, s) in enumerate(ROWS):
        for c, kind in enumerate(('points', 'text')):
            e.tracing = True
            e.trace = []
            e.run_frame(dict(base, **s), w=W, h=H, is_filter=True)
            img = replay.replay(e, content=scene(kind))
            assert np.isfinite(img).all()
            sheet.paste(Image.fromarray(to8(img)), (label_w + c * (W + 10), r * (H + 8)))
        d.text((10, r * (H + 8) + H // 2), name, font=font, fill=(235, 235, 235), anchor='lm')
        print(name, 'done', flush=True)
    sheet.save(out)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else '/tmp/iris_samples.png')
