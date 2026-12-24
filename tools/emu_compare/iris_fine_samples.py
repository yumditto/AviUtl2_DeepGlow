"""1.10.0 の「重なりの数・間隔」と「解像度」の見本画像を、本物のシェーダ (.auf2 の中の HLSL) を疑似 GPU (lavapipe) で動かして作る。

使い方: LUMINA_NEW=... python3 iris_fine_samples.py 出力.png
上: 光の点 1 つに掛けた絞り (羽根 6 枚・輪郭のくっきり 100%・解像度 フル)。縦 = 重なりの数、横 = 重なりの間隔。いちばん上は今までの「自動」。
下: フル HD に掛けて、光の点のまわりを切り出したもの (拡大していない)。横 = 解像度。
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ.setdefault('REPLAY_MAX_TEXELS', '200000000')  # フルは FFT が大きい
from emu_d3d import Emu
import replay
from iris_samples import SHAPE_DIR, FONT, load_shape, to8

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
CELL, GAP, LABEL, HEAD = 320, 8, 190, 34


def point(cx, cy, r, color):
    """黒の上に、半径 r の光の点を 1 つ"""
    def content(role, w, h):
        y, x = np.mgrid[0:h, 0:w].astype(np.float32)
        m = np.clip(r - np.hypot(x + 0.5 - cx, y + 0.5 - cy) + 0.5, 0, 1)[..., None]
        return np.concatenate([np.array(color, np.float32) * m, np.ones((h, w, 1), np.float32)], -1).astype(np.float16)
    return content


def main(out):
    e = Emu(NEW)
    e.init()
    e.tracing = True
    e.host_layers = {}
    e.map_content = lambda role, w, h: load_shape(role[len('res:image:'):])
    for f in sorted(os.listdir(SHAPE_DIR)):
        e.image_sizes[f] = Image.open(os.path.join(SHAPE_DIR, f)).size

    def draw(s, content, w, h):
        e.trace = []
        e.run_frame({'グロー::種類': 2, **s}, w=w, h=h, is_filter=True)
        assert not e.log, e.log
        img = replay.replay(e, content=content)
        assert np.isfinite(img).all()
        return to8(img)

    font, head = ImageFont.truetype(FONT, 19), ImageFont.truetype(FONT, 17)
    sheet = Image.new('RGB', (LABEL + 3 * (CELL + GAP), 2 * HEAD + 7 * (CELL + GAP) + 12), (24, 24, 24))
    d = ImageDraw.Draw(sheet)

    def row(y, label, cells, heads):
        d.multiline_text((12, y + HEAD + CELL // 2), label, font=font, fill=(235, 235, 235), anchor='lm', spacing=8)
        for i, (img, name) in enumerate(zip(cells, heads)):
            x = LABEL + i * (CELL + GAP)
            sheet.paste(Image.fromarray(img), (x, y + HEAD))
            if name: d.text((x + CELL // 2, y + HEAD // 2), name, font=head, fill=(200, 200, 200), anchor='mm')
        print(label.replace('\n', ' '), 'done', flush=True)

    # 重なりの数と間隔
    c = CELL / 2
    small = lambda s: draw({'半径': 120.0, '露出': 7.5, '絞り::解像度': 2, **s}, point(c, c, 2.5, (1.0, 0.72, 0.38)), CELL, CELL)
    row(0, '重なりの数\n自動 (今まで)', [small({'絞り::輪郭のくっきり': k}) for k in (0.0, 50.0, 100.0)],
        ('くっきり 0%', 'くっきり 50%', 'くっきり 100%'))
    y = HEAD + CELL + GAP
    for n in (3, 6, 15):
        first = n == 3
        row(y - (0 if first else HEAD), f'重なりの数 {n}\n(くっきり 100%)',
            [small({'絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': float(n), '絞り::重なりの間隔': k}) for k in (0.0, 50.0, 100.0)],
            ('間隔 0%', '間隔 50%', '間隔 100%') if first else (None,) * 3)
        y += CELL + GAP + (HEAD if first else 0)

    # 解像度
    px, py = 960.0, 540.0
    x0, y0 = int(px) - CELL // 2, int(py) - CELL // 2
    big = lambda s, k: draw({'半径': 200.0, '露出': 8.0, '絞り::解像度': k, **s}, point(px, py, 2.5, (0.62, 0.82, 1.0)), 1920, 1080)[y0:y0 + CELL, x0:x0 + CELL]
    shape = lambda f: {'絞り::形': 1, '絞り::形の画像': f, '絞り::輪郭のくっきり': 100.0}
    for i, (label, s) in enumerate((('六角形\n数 6', {'絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': 6.0}),
                                    ('星\n数 4', {**shape('星.png'), '絞り::重なりの数': 4.0}),
                                    ('雪\n数 2', {**shape('雪.png'), '絞り::重なりの数': 2.0}))):
        row(y - (0 if i == 0 else HEAD), label, [big(s, k) for k in (0, 1, 2)],
            ('解像度 自動 (今まで)', '解像度 1/2', '解像度 フル') if i == 0 else (None,) * 3)
        y += CELL + GAP + (HEAD if i == 0 else 0)
    sheet.save(out)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else '/tmp/iris_fine_samples.png')
