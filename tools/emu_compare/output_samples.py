"""1.9.0 の見本画像 (docs/S26_見本.png) を、本物のシェーダ (.auf2 の中の HLSL) を疑似 GPU (lavapipe) で動かして作る。

使い方: LUMINA_NEW=... python3 output_samples.py 出力.png
上から: 絞りの形をレイヤーから / トーンマッピング / レンズダートの色・範囲・表示 / ソフトライト。どれも画面全体に掛けた場合。
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
FONT = '/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf'
W, H, COLS, GAP, LABEL = 384, 216, 4, 8, 30


def font(size): return ImageFont.truetype(FONT, size)


def pack(rgb, a): return np.concatenate([rgb * a[..., None], a[..., None]], -1).astype(np.float16)


def lights(w, h, spots, bg=None):
    """暗い背景に、色の付いた光の点 (x, y, 半径, 色)"""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    rgb = np.zeros((h, w, 3), np.float32) + (np.array(bg, np.float32) if bg else 0.0)
    for px, py, r, col in spots:
        m = np.clip(r + 0.5 - np.hypot(x - px * w, y - py * h), 0, 1)[..., None]
        rgb = rgb * (1 - m) + np.array(col, np.float32) * m
    return pack(rgb, np.ones((h, w), np.float32))


POINTS = [(0.16, 0.32, 3, (1.0, 1.0, 1.0)), (0.50, 0.58, 3, (1.0, 0.75, 0.35)), (0.82, 0.30, 3, (0.45, 0.75, 1.0)),
          (0.27, 0.80, 2.5, (1.0, 0.45, 0.6)), (0.72, 0.82, 2.5, (0.7, 1.0, 0.6))]
STAGE = [(0.14, 0.40, 12, (1.0, 0.12, 0.08)), (0.32, 0.62, 12, (1.0, 0.55, 0.05)), (0.50, 0.36, 12, (0.15, 1.0, 0.2)),
         (0.68, 0.62, 12, (0.1, 0.35, 1.0)), (0.86, 0.40, 12, (0.9, 0.2, 1.0))]
LAMPS = [(0.28, 0.42, 9, (1.0, 0.45, 0.1)), (0.74, 0.55, 9, (0.15, 0.4, 1.0))]


def glyph(text, size=300):
    """テキストのレイヤー (透明な背景に白い文字)"""
    img = Image.new('L', (400, 400), 0)
    ImageDraw.Draw(img).text((200, 200), text, font=font(size), fill=255, anchor='mm')
    a = np.asarray(img, np.float32) / 255
    return pack(np.ones((400, 400, 3), np.float32), a)


def word(w, h, text, color):
    img = Image.new('L', (w, h), 0)
    ImageDraw.Draw(img).text((w / 2, h / 2), text, font=font(int(h * 0.34)), fill=255, anchor='mm', stroke_width=2)
    a = np.asarray(img, np.float32)[..., None] / 255
    return pack(np.array(color, np.float32) * a, np.ones((h, w), np.float32))


def dirt(w=640, h=360):
    """色の付いた汚れ (丸い跡と細いきず)"""
    rng = np.random.default_rng(12)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    rgb = np.zeros((h, w, 3), np.float32)
    hues = [(1.0, 0.35, 0.3), (0.3, 0.7, 1.0), (1.0, 0.85, 0.35), (0.5, 1.0, 0.55), (0.85, 0.5, 1.0)]
    for i in range(70):
        cx, cy, r = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(6, 34)
        d = np.hypot(x - cx, y - cy) / r
        m = np.clip((1 - d) * r / 3, 0, 1) * (0.35 + 0.65 * np.clip(d, 0, 1) ** 3) * rng.uniform(0.25, 0.9)
        rgb = np.maximum(rgb, m[..., None] * np.array(hues[i % 5], np.float32))
    for i in range(14):
        x0, y0, th, L = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(0, np.pi), rng.uniform(40, 160)
        d = np.abs((x - x0) * np.sin(th) - (y - y0) * np.cos(th)); t = (x - x0) * np.cos(th) + (y - y0) * np.sin(th)
        rgb = np.maximum(rgb, (np.clip(1.2 - d, 0, 1) * (np.abs(t) < L) * 0.5)[..., None])
    return pack(rgb, np.ones((h, w), np.float32))


class Studio:
    def __init__(self):
        self.e = Emu(NEW); self.e.init(); self.e.tracing = True
        self.pictures = {}
        self.src = None
        replay.attach(self.e, content=self.content)

    def content(self, role, w, h):
        if role == 'src': return self.src
        return self.pictures.get(role.replace('res:', '').rstrip('+'), np.zeros((h, w, 4), np.float16))

    def layer(self, img):
        self.pictures['layer:2'] = img
        self.e.host_layers = {2: (img.shape[1], img.shape[0])}

    def shot(self, src, settings):
        self.src = src
        self.e.trace = []
        self.e.run_frame(settings, w=W, h=H, is_filter=True)
        img = replay.replay(self.e, content=self.content)
        assert np.isfinite(img).all() and not self.e.log, self.e.log
        return Image.fromarray((np.clip(img[..., :3], 0, 1) * 255 + 0.5).astype(np.uint8))


def fit(img):
    """レイヤーの絵そのもの (黒の上)"""
    rgb = (np.clip(img[..., :3], 0, 1) * 255).astype(np.uint8)
    im = Image.fromarray(rgb); im.thumbnail((W, H))
    out = Image.new('RGB', (W, H)); out.paste(im, ((W - im.width) // 2, (H - im.height) // 2))
    return out


def main(path):
    s = Studio()
    points, stage, lamps = lights(W, H, POINTS), lights(W, H, STAGE), lights(W, H, LAMPS)
    sections = []

    iris = {'グロー::種類': 2, '絞り::形': 2, '半径': 55.0, '露出': 3.5, '絞り::輪郭のくっきり': 80.0}
    cells = []
    for text in ('♪', '猫'):
        s.layer(glyph(text))
        cells += [(f'レイヤーのテキスト「{text}」', fit(s.pictures['layer:2'])), ('その形で光る', s.shot(points, iris))]
    sections.append(('絞りの形をレイヤーから (輪郭のくっきり 80%)', cells))

    base = {'半径': 70.0, '露出': 3.0}
    kinds = ['なし', 'ソフト', 'フィルミック', 'シネマ', 'ラインハルト', 'ラインハルト 2', 'ハブル', 'AgX', '彩度を抑える']
    new = {0: ' (今までと同じ)', 1: ' (今までと同じ)', 2: ' (今までと同じ)', 3: ' (今までと同じ)'}
    cells = [(name + new.get(k, ''), s.shot(stage, dict(base, **{'トーンマッピング': k}))) for k, name in enumerate(kinds)]
    cells += [(f'AgX・強さ {v}%', s.shot(stage, dict(base, **{'トーンマッピング': 7, 'トーンマッピングの強さ': float(v)}))) for v in (66, 33)]
    cells += [('彩度を抑える・強さ 50%', s.shot(stage, dict(base, **{'トーンマッピング': 8, 'トーンマッピングの強さ': 50.0})))]
    sections.append(('トーンマッピングの種類と強さ (露出 +3)', cells))

    s.layer(dirt())
    base = {'半径': 150.0, '露出': 2.5, 'レンズダート::種類': 3, 'レンズダート::強さ': 6.0}
    d = lambda **kw: dict(base, **{('レンズダート::' if k != '表示' else '') + k: v for k, v in kw.items()})
    cells = [('汚れのレイヤー', fit(s.pictures['layer:2'])), ('光の色に染める 100% (今までと同じ)', s.shot(lamps, d())),
             ('光の色に染める 0% (汚れの色のまま)', s.shot(lamps, d(光の色に染める=0.0))),
             ('0%・範囲の露出 +2', s.shot(lamps, d(光の色に染める=0.0, 範囲の露出=2.0))),
             ('0%・露出 +4・ガンマ 0.4 (光の近くだけ)', s.shot(lamps, d(光の色に染める=0.0, 範囲のガンマ=0.4, 範囲の露出=4.0))),
             ('0%・ガンマ 2 (遠くまで)', s.shot(lamps, d(光の色に染める=0.0, 範囲のガンマ=2.0))),
             ('拡大率 40%・端を繰り返す・露出 +2', s.shot(lamps, d(光の色に染める=0.0, 拡大率=40.0, 端を繰り返す=1, 範囲の露出=2.0))),
             ('自動生成 (今までと同じ)', s.shot(lamps, d(種類=1)))]
    sections.append(('レンズダートの色と範囲', cells))

    v = dict(光の色に染める=0.0, 範囲の露出=2.0)
    cells = [('表示: レンズダートの画像', s.shot(lamps, d(表示=4, **v))), ('表示: レンズダートの範囲', s.shot(lamps, d(表示=5, **v))),
             ('表示: レンズダートのみ', s.shot(lamps, d(表示=6, **v)))]
    s.layer(glyph('♪'))
    cells.append(('表示: 絞りの形', s.shot(points, dict(iris, 表示=3))))
    sections.append(('確認用の表示', cells))

    white = word(W, H, 'GLOW', (0.9, 0.9, 0.95))
    base = {'半径': 80.0, '露出': 1.5, 'ティントの色': 0xff5a28}
    cells = [(n, s.shot(white, dict(base, **{'ティント': k}))) for n, k in (('ティント: なし', 0), ('オーバーレイ (今までと同じ)', 2), ('ソフトライト', 5), ('カラー化 (今までと同じ)', 3))]
    sections.append(('ソフトライト', cells))

    rows = [(title, cells[i:i + COLS] if i else cells[:COLS], i == 0) for title, cells in sections for i in range(0, len(cells), COLS)]
    height = sum((48 if first else 0) + LABEL + H + GAP for _, _, first in rows) + 10
    sheet = Image.new('RGB', (COLS * (W + GAP) + GAP, height), (26, 26, 30))
    dr = ImageDraw.Draw(sheet)
    y = 4
    for title, cells, first in rows:
        if first:
            dr.text((GAP, y + 26), title, font=font(24), fill=(255, 215, 140), anchor='lm'); y += 48
        for i, (name, img) in enumerate(cells):
            x = GAP + i * (W + GAP)
            dr.text((x, y + LABEL / 2), name, font=font(19), fill=(230, 230, 230), anchor='lm')
            sheet.paste(img, (x, y + LABEL))
        y += LABEL + H + GAP
    sheet.save(path)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else '/tmp/output_samples.png')
