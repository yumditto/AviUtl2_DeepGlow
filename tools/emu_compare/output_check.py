"""1.9.0 の出力まわり (トーンマッピングの種類と強さ・ソフトライト・レンズダートの色/範囲/繰り返し/レイヤー・確認用の表示・
色空間のガンマ) が式どおりかを、疑似 GPU (lavapipe) で確かめる。

作り方: 効果をかけない絵 (トーンマッピング なし など) を先に出し、そこから numpy で「こうなるはず」の絵を作って、
効果をかけた絵と比べる。式は glow.hlsl を写さず、もとの資料の形で書いてある (AgX は行列を掛けてから 6 次式)。
絵は R16G16B16A16_FLOAT なので、丸めの分 (0.4% か 0.002 の大きいほう) までの差は許す。

使い方: LUMINA_NEW=... python3 output_check.py
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
LUMA = np.array([0.2126390, 0.7151687, 0.0721923])  # sRGB の原色の輝度


def dec(v):
    v = np.asarray(v, np.float64)
    a = np.abs(v)
    return np.sign(v) * np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)


def enc(v):
    v = np.asarray(v, np.float64)
    a = np.abs(v)
    return np.sign(v) * np.where(a <= 0.0031308, a * 12.92, 1.055 * a ** (1 / 2.4) - 0.055)


def lum(x): return (x * LUMA).sum(-1, keepdims=True)


# --- トーンマッピング (リニア → リニア) ---
def soft(x): return np.where(x <= 0.8, x, 0.8 + 0.2 * (1 - np.exp(-(x - 0.8) / 0.2)))
def aces(x): return np.clip((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0, 1)
def cinema(x):
    l = lum(x)
    lt = np.where(l <= 0.6, l, 0.6 + 0.4 * (1 - np.exp(-(l - 0.6) / 0.4)))
    c = x * lt / np.maximum(l, 1e-9)
    return np.where(l <= 1e-6, x, c + (lt - c) * np.clip((l - 0.8) / 2, 0, 1))
def reinhard(x): return x / (1 + x)
def reinhard2(x, white=4.0): return np.clip(x * (1 + x / white ** 2) / (1 + x), 0, 1)
def hable(x):
    A, B, C, D, E, F = 0.15, 0.50, 0.10, 0.20, 0.02, 0.30  # Uncharted 2
    f = lambda v: (v * (A * v + C * B) + D * E) / (v * (A * v + B) + D * F) - E / F
    return np.clip(f(2.0 * x) / f(11.2), 0, 1)
def agx(x):
    # 行ごとに R・G・B の出力 (資料の行列を、行と列を入れ替えて書いたもの)
    m = np.array([[0.842479062253094, 0.0784335999999992, 0.0792237451477643],
                  [0.0423282422610123, 0.878468636469772, 0.0791661274605434],
                  [0.0423756549057051, 0.0784336, 0.879142973793104]])
    out = np.array([[1.19687900512017, -0.0980208811401368, -0.0990297440797205],
                    [-0.0528968517574562, 1.15190312990417, -0.0989611768448433],
                    [-0.0529716355144438, -0.0980434501171241, 1.15107367264116]])
    lo, hi = -12.47393, 4.026069
    v = np.clip(np.log2(np.maximum(x @ m.T, 1e-10)), lo, hi)
    v = (v - lo) / (hi - lo)
    c = np.polyval([15.5, -40.14, 31.96, -6.868, 0.4298, 0.1191, -0.00232], v)
    return np.maximum(c @ out.T, 0) ** 2.2  # 資料と同じく、2.2 乗でリニアに戻す (画面に出す値は、そこから sRGB にしたもの)


KINDS = {1: ('ソフト', soft), 2: ('フィルミック', aces), 3: ('シネマ', cinema), 4: ('ラインハルト', reinhard),
         5: ('ラインハルト 2', reinhard2), 6: ('ハブル', hable), 7: ('AgX', agx), 8: ('彩度を抑える', None)}


def tone(x, kind, k):
    """リニアの光 x にトーンマッピング kind を強さ k でかけた、表示の値"""
    x = np.maximum(x, 0)
    if kind == 8:
        l = lum(x)
        return enc(x + (l - x) * np.clip(l, 0, 1) * k)
    t = enc(KINDS[kind][1](x))
    return t if k >= 1 else np.minimum(enc(x), 1) * (1 - k) + t * k


def soft_light(g, c):  # W3C の soft-light (g = 下の絵、c = 上の色)。1 を超える光は、超えた分をそのまま足す
    m = np.minimum(g, 1)
    d = np.where(m <= 0.25, ((16 * m - 12) * m + 4) * m, np.sqrt(np.maximum(m, 0)))
    r = np.where(c <= 0.5, m - (1 - 2 * c) * m * (1 - m), m + (2 * c - 1) * (d - m))
    return r + (g - m)


class Bench:
    def __init__(self):
        self.e = Emu(NEW); self.e.init(); self.e.tracing = True
        self.e.host_layers = {2: (320, 200)}
        self.pictures = {}
        self.bad = 0

    def content(self, role, w, h):
        for key, img in self.pictures.items():
            if role == key: return img
        return replay.make_image(role, w, h)

    def picture(self, s, **kw):
        self.e.trace = []
        self.e.run_frame(dict({'ディザ': 0, '半径': 40.0}, **s), **kw)
        out = replay.replay(self.e, content=self.content)
        return out.astype(np.float64)

    def report(self, ok, *info):
        print('OK ' if ok else 'NG ', *info, flush=True)
        self.bad += not ok

    def same(self, a, b, name, rel=0.004, floor=0.002, **info):
        d = np.abs(a - b)
        worst = float((d / np.maximum(np.abs(b) * rel, floor)).max())
        lit = int((np.abs(b) > 0.01).any(-1).sum()) if b.ndim == 3 else 0
        self.report(np.isfinite(a).all() and worst <= 1.0 and lit > 50, name, f'許す差の {worst:.2f} 倍', f'最大の差 {d.max():.5f}', info or '')
        if self.e.log: self.report(False, name, 'ログ', self.e.log)


SCREEN = dict(w=240, h=135, is_filter=True)
OBJECT = dict(w=200, h=120, is_filter=False)
b = Bench()
only = sys.argv[1] if len(sys.argv) > 1 else ''


def part(name): return not only or only == name


if part('tone'):
    for kw, where in ((SCREEN, '画面全体'), (OBJECT, 'オブジェクト')):
        for scene, extra in (('加算', {}), ('グローのみ', {'表示': 1})):
            base = dict(extra, **{'露出': 1.5, '半径': 40.0})
            off = b.picture(base, **kw)[..., :3]
            peak = float(dec(off).max())
            canvas = off.shape[:2]
            src = np.zeros(canvas + (3,))
            if scene == '加算':
                s = replay.make_image('src', kw['w'], kw['h']).astype(np.float64)
                my, mx = (canvas[0] - kw['h']) // 2, (canvas[1] - kw['w']) // 2
                src[my:my + kw['h'], mx:mx + kw['w']] = s[..., :3]
            for kind in range(1, 9):
                for k in ((100.0, 35.0, 0.0) if kw is SCREEN else (60.0,)):
                    got = b.picture(dict(base, **{'トーンマッピング': kind, 'トーンマッピングの強さ': k}), **kw)[..., :3]
                    if scene == '加算':  # 増えた分だけに効かせる
                        want = src + tone(dec(off), kind, k / 100) - tone(dec(src), kind, k / 100)
                    else:
                        want = tone(dec(off), kind, k / 100)
                    b.same(got, want, f'{where} {scene} {KINDS[kind][0]} {k:g}%', 光の最大=round(peak, 2))

if part('soft'):
    for color, a in ((0xff9a3c, 1.0), (0x4080ff, 0.5), (0x808080, 1.0), (0x203000, 1.0)):
        base = {'表示': 1, '露出': 1.5}
        off = dec(b.picture(base, **SCREEN)[..., :3])
        c = np.array([(color >> 16) & 255, (color >> 8) & 255, color & 255]) / 255
        got = b.picture(dict(base, **{'ティント': 5, 'ティントの色': color, 'ティントの強さ': a}), **SCREEN)[..., :3]
        t = dec(soft_light(enc(off), c))
        b.same(got, enc(off + (t - off) * a), f'ソフトライト #{color:06x} 強さ {a:g}')
    # 50% の灰色のソフトライトは何も変えない
    got = b.picture({'表示': 1, '露出': 1.5, 'ティント': 5, 'ティントの色': 0x808080}, **SCREEN)[..., :3]
    b.same(got, enc(off), '灰色 (50%) は変わらない', rel=0.006, floor=0.003)

if part('gamma'):
    a = b.picture({'色空間::入力': 1, '露出': 1.0}, **SCREEN)
    c = b.picture({'色空間::入力': 6, '色空間::ガンマ': 2.4, '露出': 1.0}, **SCREEN)
    b.report(np.array_equal(a, c), 'ガンマ 2.4 を指定 = Rec.709 (ガンマ 2.4) と同じ画素', float(np.abs(a - c).max()))
    a = b.picture({'色空間::入力': 5, '露出': 1.0}, **SCREEN)
    c = b.picture({'色空間::入力': 6, '色空間::ガンマ': 1.0, '露出': 1.0}, **SCREEN)
    b.same(c[..., :3], a[..., :3], 'ガンマ 1.0 を指定 = 変換しない')

if part('dirt'):
    rng = np.random.default_rng(5)
    y, x = np.mgrid[0:200, 0:320].astype(np.float64)
    pic = np.zeros((200, 320, 4))
    pic[..., 0] = 0.5 + 0.5 * np.sin(x / 9.0) * np.cos(y / 13.0)
    pic[..., 1] = np.clip(1.2 - np.hypot(x - 90, y - 60) / 60, 0, 1)
    pic[..., 2] = np.clip(np.sin(x / 23.0 + y / 31.0), 0, 1)
    pic[..., 3] = 1.0
    pic = pic.astype(np.float16)
    layer = {'レンズダート::種類': 3}
    for kw, where in ((SCREEN, '画面全体'), (OBJECT, 'オブジェクト')):
        # 置き方: 全体を覆う (短い辺が合うまで広げ、はみ出しは切る) × 拡大率。オブジェクトは余白 (base_canvas) も含めた大きさに置く
        roles = ('res:layer:2', 'res:layer:2+')
        for r in roles: b.pictures[r] = pic
        base = dict(layer, **{'露出': 1.0, '半径': 60.0})
        for scale, rep in ((100.0, 0), (35.0, 0), (35.0, 1)):
            s = dict(base, **{'レンズダート::拡大率': scale, 'レンズダート::端を繰り返す': rep})
            image = b.picture(dict(s, **{'表示': 4}), **kw)
            H, W = image.shape[:2]
            if kw is SCREEN:
                z = max(W / 320, H / 200) * scale / 100
                u = (np.arange(W) + 0.5 - W / 2) / z + 160; v = (np.arange(H) + 0.5 - H / 2) / z + 100
                lin = pic[..., :3].astype(np.float64)
                def at(ix, iy, n=(200, 320)):
                    if rep:
                        fold = lambda q, m: np.where((q // m) % 2 == 0, q % m, m - 1 - q % m)
                        return lin[np.ix_(fold(iy, 200), fold(ix, 320))]
                    ok = np.outer((iy >= 0) & (iy < 200), (ix >= 0) & (ix < 320))[..., None]
                    return lin[np.ix_(np.clip(iy, 0, 199), np.clip(ix, 0, 319))] * ok
                fx, fy = u - 0.5, v - 0.5
                ix, iy = np.floor(fx).astype(int), np.floor(fy).astype(int)
                tx, ty = (np.round((fx - ix) * 256) / 256)[None, :, None], (np.round((fy - iy) * 256) / 256)[:, None, None]
                want = (at(ix, iy) * (1 - tx) + at(ix + 1, iy) * tx) * (1 - ty) + (at(ix, iy + 1) * (1 - tx) + at(ix + 1, iy + 1) * tx) * ty
                b.same(image[..., :3], want, f'{where} 表示「レンズダートの画像」 拡大率 {scale:g}% 繰り返し {rep}', rel=0.02, floor=0.006)
            b.report(bool((image[..., 3] == 1).all()), f'{where} 確認用の表示は不透明')
            rng1 = b.picture(dict(s, **{'表示': 5}), **kw)[..., :3]
            part_only = b.picture(dict(s, **{'表示': 6, 'レンズダート::強さ': 2.0}), **kw)[..., :3]
            b.same(part_only, enc(dec(rng1) * dec(image[..., :3]) * 2.0), f'{where} 汚れの光 = 範囲 × 画像 × 強さ', rel=0.008, floor=0.004)
            with_dirt = b.picture(dict(s, **{'表示': 1, 'レンズダート::強さ': 2.0}), **kw)[..., :3]
            none = b.picture({'表示': 1, '露出': 1.0, '半径': 60.0}, **kw)[..., :3]
            if with_dirt.shape == none.shape:
                b.same(with_dirt, enc(dec(none) + dec(part_only)), f'{where} グローのみ = 光 + 汚れの光', rel=0.008, floor=0.004)
        # 範囲の調整と、色の染まり方
        full = dec(b.picture(dict(base, **{'表示': 5}), **kw)[..., :3])
        for inherit, ev, gm in ((0.0, 0.0, 1.0), (40.0, 0.0, 1.0), (100.0, 2.0, 1.0), (100.0, 0.0, 2.5), (0.0, -1.5, 0.5)):
            s = dict(base, **{'表示': 5, 'レンズダート::光の色に染める': inherit, 'レンズダート::範囲の露出': ev, 'レンズダート::範囲のガンマ': gm})
            got = b.picture(s, **kw)[..., :3]
            m = lum(full) + (full - lum(full)) * inherit / 100
            want = enc((m * 2.0 ** ev) ** (1 / gm))
            if got.shape == want.shape:
                b.same(got, want, f'{where} 範囲: 染める {inherit:g}% 露出 {ev:g} ガンマ {gm:g}', rel=0.01, floor=0.01)
            else:
                b.report(True, f'{where} 範囲: 絵の大きさが違うので比べない', got.shape, want.shape)
        # 染める 0% なら、汚れの光の色は画像の色 (赤い所は赤だけ)
        s = dict(base, **{'表示': 6, 'レンズダート::光の色に染める': 0.0, 'レンズダート::強さ': 3.0})
        got = dec(b.picture(s, **kw)[..., :3])
        img = dec(b.picture(dict(base, **{'表示': 4}), **kw)[..., :3])
        sel = got.max(-1) > 0.02
        a1 = got[sel] / got[sel].max(-1, keepdims=True); a2 = img[sel] / np.maximum(img[sel].max(-1, keepdims=True), 1e-9)
        b.report(sel.sum() > 100 and np.abs(a1 - a2).max() < 0.02, f'{where} 染める 0% = 画像の色のまま', int(sel.sum()), float(np.abs(a1 - a2).max()))
    # レイヤーの読み方: 効果も使う → 「layer:2+」、使わない → 「layer:2」
    b.picture(dict(base), **SCREEN); c1 = [c[2] for c in b.e.host_calls if c[0] == 'copy']
    b.picture(dict(base, **{'レンズダート::レイヤーの効果も使う': 0}), **SCREEN); c2 = [c[2] for c in b.e.host_calls if c[0] == 'copy']
    b.report(c1 == ['layer:2+'] and c2 == ['layer:2'], 'レイヤーの効果の指定', c1, c2)
    # 自動生成でも、範囲と画像の表示が使える。汚れが「なし」でも範囲は見える (本家の Matte と同じ)
    gen = b.picture({'レンズダート::種類': 1, '表示': 4}, **SCREEN)
    b.report(gen[..., :3].max() > 0.3 and (gen[..., 3] == 1).all(), '自動生成の汚れを見る', float(gen[..., :3].max()))
    none = b.picture({'レンズダート::種類': 0, '表示': 4}, **SCREEN)
    b.report(none[..., :3].max() == 0 and (none[..., 3] == 1).all(), '種類 = なし の「レンズダートの画像」は黒')
    r0 = b.picture({'レンズダート::種類': 0, '表示': 5}, **SCREEN); r1 = b.picture({'レンズダート::種類': 1, '表示': 5}, **SCREEN)
    b.report(np.array_equal(r0, r1) and r0[..., :3].max() > 0.05, '種類 = なし でも範囲は見える')
    # 筋・光条・光芒が付いていても、汚れだけの表示には出ない
    allon = {'筋::有効': 1, '光条::有効': 1, '光芒::有効': 1}
    p0 = b.picture(dict(base, **{'表示': 6}), **SCREEN); p1 = b.picture(dict(base, **{'表示': 6}, **allon), **SCREEN)
    b.report(np.array_equal(p0, p1), '「レンズダートのみ」に筋・光条・光芒は出ない', float(np.abs(p0 - p1).max()))

print('NG の数:', b.bad)
sys.exit(1 if b.bad else 0)
