"""1.9.0 の「絞り::形 = 別のレイヤー」と、表示「絞りの形」を、疑似 GPU (lavapipe) で確かめる。

- 形: レイヤーの絵から作った核の FFT の結果を、iris_shape_check.py と同じ別の求め方と比べる。同じ絵を画像ファイルで
  渡したときとも比べる (画像ファイルは CPU で、レイヤーは GPU で縮めるので、少しだけ違ってよい)
- 読み方: レイヤーの効果も使う (layer:番号+)、使えない本体での読み直し、自分のレイヤー、動かないレイヤーでは作り直さないこと、
  動くレイヤーでは毎回作り直すこと、使えないレイヤーでは多角形と同じ絵になること
- 入れ子: 写している最中に、本体が別のスレッドからこの DLL の描画を呼んでも、固まらず、外側の絵が変わらないこと
- 表示: 形の輪郭・大きさ (いちばん遠い所が短い辺の 45%)・中心

使い方: LUMINA_NEW=... python3 iris_layer_check.py [shape|route|view|nest]
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import replay
from iris_check import convolve
from iris_shape_check import make_emu, put, coverage, as_image, convolved, reference_kernel, SHAPES, heart, star, moon

BASE = {'グロー::種類': 2, '絞り::形': 2}
bad = 0


def report(ok, *info):
    global bad
    print('OK ' if ok else 'NG ', *info, flush=True)
    bad += not ok


class Bench:
    def __init__(self, layers):
        """layers: {番号: 絵 (h, w, 4)}"""
        self.e = make_emu()
        self.e.tracing = True
        self.set(layers)
        replay.attach(self.e, content=self.content)

    def set(self, layers):
        self.layers = layers
        self.e.host_layers = {k: (v.shape[1], v.shape[0]) for k, v in layers.items()}

    def content(self, role, w, h):
        if role == 'stale': return np.full((h, w, 4), np.nan, np.float16)
        if role.startswith('res:layer:'): return self.layers[int(role[len('res:layer:'):].rstrip('+'))]
        if role.startswith('res:image:'): return self.e.images[role[len('res:image:'):]]
        return replay.make_image(role, w, h)

    def frame(self, s, **kw):
        self.e.run_frame(dict(BASE, **s), **kw)
        return self.e.trace

    def picture(self, s, **kw):
        self.frame(s, **kw)
        return replay.replay(self.e, content=self.content)[..., :3].astype(np.float64)

    def copies(self): return [c[2] for c in self.e.host_calls if c[0] == 'copy']
    def reads(self): return self.e.map_reads.count('gpu')


def place(img, w, h, x, y):
    """w × h の何も無いレイヤー (img が不透明なら、その地の色) の (x, y) に絵を置く"""
    out = np.zeros((h, w, 4), np.float16)
    if img[0, 0, 3] == 1: out[:] = img[0, 0]
    out[y:y + img.shape[0], x:x + img.shape[1]] = img
    return out


only = sys.argv[1] if len(sys.argv) > 1 else ''
def part(name): return not only or only == name


if part('shape'):
    screen = dict(w=240, h=160, is_filter=True)
    cases = [
        ('heart', as_image(coverage(heart), 'alpha'), 0, {'半径': 60.0}, dict(w=240, h=160)),
        ('heart', as_image(coverage(heart), 'black'), 0, {'半径': 60.0, '絞り::回転': 35.0, '絞り::輪郭のくっきり': 60.0}, screen),
        ('star', as_image(coverage(star), 'white'), 1, {'半径': 60.0, '絞り::輪郭のくっきり': 100.0}, screen),
        ('ring', as_image(coverage(SHAPES['ring'], 700), 'alpha'), 2, {'半径': 60.0, '絞り::輪郭のくっきり': 40.0}, screen),
        # 大きなレイヤーのすみに小さく描いた形 (使う範囲だけを細かく読み直す)
        ('star', place(as_image(coverage(star, 180), 'alpha'), 1280, 720, 930, 60), 0, {'半径': 60.0, '絞り::輪郭のくっきり': 100.0}, screen),
        ('moon', place(as_image(coverage(moon, 500), 'black'), 1920, 1080, 40, 500), 0, {'半径': 70.0, '絞り::輪郭のくっきり': 30.0}, screen),
        ('dots', place(as_image(coverage(SHAPES['dots'], 90), 'alpha'), 640, 360, 1, 2), 0, {'半径': 60.0}, screen),
    ]
    for name, img, source, st, kw in cases:
        b = Bench({2: img})
        s = dict(st, **{'絞り::形の取り方': source})
        tr = b.frame(s, **kw)
        used = [v['cs'] for v in tr if v['op'] == 'dispatch']
        if 'cs_iris_kernel_image' not in used or 'cs_iris_reduce' not in used:
            report(False, name, '画像の核のパスが無い', used, b.e.log); continue
        p, a, g = convolved(b.e, tr, b.content)
        ref = convolve(a, reference_kernel(p, SHAPES[name], np.deg2rad(st.get('絞り::回転', 0.0))), p['energy'][:3])
        peak = ref.max(); err = np.abs(g - ref); lit = ref > 0.02 * peak
        final = replay.replay(b.e, content=b.content)
        worst, mean = float(err.max() / peak), float(err[lit].mean() / ref[lit].mean())
        ok = worst < 0.02 and mean < 0.01 and np.isfinite(final).all() and not b.e.log
        # 同じ絵を画像ファイルで
        path = f'C:\\{name}.png'
        put(b.e, path, img)
        f = b.picture(dict(s, **{'絞り::形': 1, '絞り::形の画像': path}), **kw)
        d = float(np.abs(final[..., :3] - f).max())
        report(ok and d < 0.012, name, f'{img.shape[1]}x{img.shape[0]}', st, f'最大 {worst:.5f} 平均 {mean:.5f} 画像ファイルとの差 {d:.5f}', b.e.log or '')

if part('route'):
    screen = dict(w=200, h=150, is_filter=True)
    st = {'半径': 60.0, '絞り::輪郭のくっきり': 60.0}
    b = Bench({2: as_image(coverage(heart, 200), 'alpha'), 1: as_image(coverage(star, 200), 'alpha'), 3: as_image(coverage(moon, 200), 'alpha')})
    one = b.picture(st, **screen)
    report(b.copies() == ['layer:2+'] and not b.e.log, 'いつもはレイヤーの効果も使う', b.copies(), b.e.log)
    n = len(b.e.objs)
    tables = lambda: sum(1 for o in b.e.objs.values() if o.get('desc') and o['desc'][4] == 35)
    t0, r0 = tables(), b.reads()
    again = b.picture(st, **screen)
    report(tables() == t0 and b.reads() > r0 and np.array_equal(one, again), '動かないレイヤー: 毎回読むが、表は作り直さない', tables() - t0, b.reads() - r0)
    b.set({**b.layers, 2: as_image(coverage(star, 200), 'alpha')})
    moved = b.picture(st, **screen)
    report(tables() == t0 + 1 and np.abs(moved - one).max() > 1e-3, '絵が変わったら作り直す', float(np.abs(moved - one).max()))
    b.set({**b.layers, 2: as_image(coverage(heart, 200), 'alpha')})
    report(np.array_equal(b.picture(st, **screen), one), '元の絵に戻すと、元の絵に戻る')
    other = b.picture(dict(st, **{'絞り::レイヤーの指定': 1, '絞り::レイヤー': 2.0}), **screen)  # 番号 2 = 本体の 1 番 (星)
    report(b.copies() == ['layer:1+'] and np.array_equal(other, moved), 'レイヤー番号で指定', b.copies())
    b.picture(dict(st, **{'絞り::レイヤーの効果も使う': 0}), **screen)
    report(b.copies() == ['layer:2'], '効果を使わない', b.copies())
    b.picture(dict(st, **{'絞り::レイヤー': 0.0}), **screen)
    report(b.copies() == ['layer:3'] and not b.e.log, '自分のレイヤーは、効果なしで読む', b.copies(), b.e.log)
    b.e.layer_effects = False
    a = b.picture(st, **screen)
    report(b.copies() == ['layer:2+', 'layer:2'] and np.array_equal(a, one) and not b.e.log, '「+」を使えない本体では、効果なしで読み直す', b.copies(), b.e.log)
    b.e.layer_effects = True
    # 使えないレイヤー → 多角形と同じ絵。理由を 1 回だけログに出す
    poly = b.picture(dict(st, **{'絞り::形': 0}), **screen)
    b.set({2: np.zeros((90, 120, 4), np.float16)})
    for s, name in ((st, '何も描かれていない'), (dict(st, **{'絞り::レイヤー': -2.0}), 'レイヤーが無い'), (dict(st, **{'絞り::レイヤー': -50.0}), '範囲外')):
        a = b.picture(s, **screen); log = list(b.e.log)
        a2 = b.picture(s, **screen)
        report(np.array_equal(a, poly) and np.array_equal(a2, poly) and len(log) == 1 and not b.e.log, f'使えないレイヤーは多角形 ({name})', log, b.e.log)
    # 四角形の図形 (周りに透明な所が無く、全体が同じ色) は四角の形 = 羽根 4 枚を 45 度回したもの
    b.set({2: np.ones((160, 160, 4), np.float16) * np.array([0.5, 0.7, 0.2, 1.0], np.float16)})
    a = b.picture(st, **screen)
    d = float(np.abs(a - b.picture(dict(st, **{'絞り::形': 0, '絞り::羽根の数': 4.0, '絞り::回転': 45.0}), **screen)).max())
    report(d < 0.006 and not b.e.log, '四角形の図形は四角の形', d, b.e.log)
    # 種類が絞りでなければ、レイヤーに触らない
    b.frame({'グロー::種類': 0}, **screen)
    report(not b.copies(), '指数・ガウスではレイヤーを読まない', b.copies())
    # 大きさがまちまちのレイヤー (1 画素・とても細長い・とても大きい) でも落ちない
    for w, h in ((1, 1), (3, 700), (2500, 2), (4096, 2304)):
        img = np.zeros((h, w, 4), np.float16); img[h // 3:h // 3 + max(h // 4, 1), w // 4:w // 4 + max(w // 5, 1)] = 1.0
        b.set({2: img})
        a = b.picture(st, **screen)
        report(np.isfinite(a).all(), f'{w}x{h} のレイヤー', b.e.log or '')
    # NaN・無限大・1 を超える値が混じっていても壊れない
    img = as_image(coverage(heart, 200), 'white'); img[3, 5] = np.nan; img[7, 9, :3] = np.inf; img[90:110, 90:110, :3] *= 50.0
    b.set({2: img})
    a = b.picture(dict(st, **{'絞り::形の取り方': 1}), **screen)
    report(np.isfinite(a).all() and np.abs(a - one).max() < 0.02, 'おかしな値が混じったレイヤー', float(np.abs(a - one).max()), b.e.log or '')

if part('nest'):
    screen = dict(w=200, h=150, is_filter=True)
    layers = {1: as_image(coverage(star, 200), 'alpha'), 2: as_image(coverage(heart, 200), 'alpha')}
    ibg = {'光の元': 2, '光の元::レイヤー': -2.0, '光の元::レイヤーの効果も使う': 1}
    dirt = {'レンズダート::種類': 3, 'レンズダート::レイヤー': -2.0}
    mask = {'入力::マスク': 1, 'マスクのレイヤー': -2.0, 'マスクのレイヤーの効果も使う': 1}
    for name, s, kw in (('絞りの形', {}, screen), ('絞りの形 (オブジェクト)', {}, dict(screen, is_filter=False)), ('光の元', ibg, screen), ('レンズダート', dirt, screen),
                        ('マスク', mask, screen), ('全部', dict(ibg, **dirt, **mask), dict(screen, is_filter=False)), ('表示「絞りの形」', {'表示': 3}, screen)):
        s = dict({'半径': 60.0, 'ディザ': 0}, **s)
        b = Bench(layers)
        want = b.picture(s, **kw)
        for thread in (None, 2):
            c = Bench(layers)
            depth = [0]; calls = []
            def on_copy(dst, src):
                if not src.endswith('+') or depth[0]: return
                depth[0] += 1; calls.append(src)
                # 写しているレイヤーの中でも LuminousGlow (別の設定・別の大きさ) が使われている
                c.e.run_nested(dict(BASE, **{'半径': 90.0, '絞り::レイヤー': -2.0, '絞り::形': 1 + len(calls) % 2, 'レンズダート::種類': 1, 'ティント': 3,
                                             'トーンマッピング': 7, '露出': 3.0}), w=333, h=77, is_filter=bool(len(calls) % 2), effect_id=5, thread=thread)
                depth[0] -= 1
            c.e.on_copy = on_copy
            got = c.picture(s, **kw)
            report(calls and np.array_equal(got, want) and not c.e.log, f'写している間に中で呼ばれても同じ絵: {name}', '別のスレッド' if thread else '同じスレッド',
                   calls, c.e.log or '', '' if got.shape != want.shape else float(np.nanmax(np.abs(got - want))))

if part('view'):
    def polygon(n, rot=0.0):
        def f(x, y):
            u = ((np.arctan2(y, x) + np.pi / 2 - np.deg2rad(rot)) / (2 * np.pi / n)) % 1 - 0.5
            u = (u + 1.0) % 1.0 - 0.5  # 角が真上
            return np.hypot(x, y) < np.cos(np.pi / n) / np.cos(np.where(np.abs(u) <= 0.5, (np.abs(u) - 0.5), 0) * 2 * np.pi / n)
        return f
    def blob(img):
        v = img; y, x = np.mgrid[0:v.shape[0], 0:v.shape[1]] + 0.5
        return v.sum(), (v * x).sum() / v.sum(), (v * y).sum() / v.sum()
    dec = lambda v: np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)
    layers = {2: as_image(coverage(heart), 'alpha')}
    for kw in (dict(w=320, h=200, is_filter=True), dict(w=150, h=210, is_filter=False)):
        for n, rot in ((6, 0.0), (5, 20.0), (3, 0.0)):
            b = Bench(layers)
            s = {'絞り::形': 0, '表示': 3, '絞り::羽根の数': float(n), '絞り::回転': rot, '半径': 60.0}
            got = replay.replay((b.frame(s, **kw), b.e)[1], content=b.content)
            v = dec(got[..., 0].astype(np.float64)); H, W = v.shape; R = 0.45 * min(W, H)
            ss = 8
            gy, gx = np.mgrid[0:H * ss, 0:W * ss].astype(np.float32)
            want = polygon(n, rot)((gx + 0.5) / ss / R - W / 2 / R, (gy + 0.5) / ss / R - H / 2 / R).reshape(H, ss, W, ss).mean((1, 3))
            d = np.abs(v - want)
            report(d.mean() < 0.002 and d.max() < 0.3 and (got[..., 3] == 1).all() and np.array_equal(got[..., 0], got[..., 2]),
                   f'{W}x{H} 羽根 {n} 枚 回転 {rot:g}', f'平均の差 {d.mean():.5f} 最大 {d.max():.3f}', b.e.log or '')
        for route in (2, 1):
            b = Bench(layers)
            put(b.e, 'C:\\h.png', layers[2])
            s = {'絞り::形': route, '絞り::形の画像': 'C:\\h.png', '表示': 3, '半径': 60.0}
            got = replay.replay((b.frame(s, **kw), b.e)[1], content=b.content)
            v = dec(got[..., 0].astype(np.float64)); H, W = v.shape
            c = (np.arange(1600) + 0.5) / 800 - 1; X, Y = np.meshgrid(c, c); m = heart(X, Y)
            cx, cy = X[m].mean(), Y[m].mean(); far = np.hypot(X - cx, Y - cy)[m].max(); R = 0.45 * min(W, H) / far
            ss = 8
            gy, gx = np.mgrid[0:H * ss, 0:W * ss].astype(np.float32)
            want = heart(((gx + 0.5) / ss - W / 2) / R + cx, ((gy + 0.5) / ss - H / 2) / R + cy).reshape(H, ss, W, ss).mean((1, 3))
            d = np.abs(v - want); a0, a1 = blob(v), blob(want)
            report(d.mean() < 0.01 and abs(a0[0] / a1[0] - 1) < 0.02 and abs(a0[1] - a1[1]) < 0.5 and abs(a0[2] - a1[2]) < 0.5,
                   f'{W}x{H} ハート', 'レイヤー' if route == 2 else '画像ファイル', f'平均の差 {d.mean():.5f} 面積の比 {a0[0] / a1[0]:.4f}', b.e.log or '')
    # 種類が絞りでなければ、ふつうの絵
    b = Bench(layers)
    a = b.picture({'グロー::種類': 0, '表示': 3}, w=200, h=120, is_filter=True); c = b.picture({'グロー::種類': 0, '表示': 0}, w=200, h=120, is_filter=True)
    report(np.array_equal(a, c), '種類が絞りでなければ、最終結果を出す')

print(bad, 'NG')
sys.exit(1 if bad else 0)
