"""1.8.0 の「絞り::形 = 画像」が式どおりかを、疑似 GPU (lavapipe) で確かめる。

本体の .auf2 に画像ファイルを選ばせて動かし (偽の本体が画像を渡す。CPU への読み出しも偽の D3D が受ける)、
FFT のたたみ込みの結果を、次の別の求め方と比べる。
  核 = 帯ごとに、大きさ ρ を ρ0〜ρ1 で細かく分けて、形 S(q / ρ) を 2 / ρ³ の重みで足す (表も平均 m も使わない)
形は式 (S) で決め、重心を中心に、面積が π になる大きさにそろえる (プラグインは画像からこれを求める)。
あわせて: 画像を読むのは最初の 1 回だけ・ファイルが変わったら読み直すこと、使えない画像では多角形と同じになること。

使い方: LUMINA_NEW=... python3 iris_shape_check.py
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay
from iris_check import parse_cb, convolve

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
SIZE = 400


def heart(x, y):  # (x, y) は -1〜1、y は下向き
    X, Y = x * 1.25, -y * 1.25 + 0.1
    return (X * X + Y * Y - 1) ** 3 - X * X * Y ** 3 < 0

def star(x, y, n=5, inner=0.42):
    th = np.arctan2(y, x) + np.pi / 2
    u = np.abs((th / (2 * np.pi / n)) % 1 * 2 - 1)  # 1 = 角、0 = 谷
    a = np.pi / n
    # 角 (0.92, 0) と谷 (inner·0.92 を a だけ回した所) を結ぶ直線
    R, r = 0.92, 0.92 * inner
    phi = (1 - u) * a
    d = R * r * np.sin(a) / (R * np.sin(phi) + r * np.sin(a - phi))
    return np.hypot(x, y) < d

def ring(x, y): r = np.hypot(x, y); return (r < 0.9) & (r > 0.55)
def moon(x, y): return (np.hypot(x, y) < 0.85) & (np.hypot(x - 0.4, y + 0.1) > 0.7)
def dots(x, y): return (np.hypot(x - 0.45, y) < 0.35) | (np.hypot(x + 0.45, y - 0.2) < 0.3)
SHAPES = {'heart': heart, 'star': star, 'ring': ring, 'moon': moon, 'dots': dots}


def coverage(fn, n=SIZE, ss=4):
    c = (np.arange(n * ss) + 0.5) / (n * ss) * 2 - 1
    x, y = np.meshgrid(c, c)
    return fn(x, y).reshape(n, ss, n, ss).mean((1, 3)).astype(np.float32)


def as_image(cov, style):
    c = cov[..., None]
    if style == 'alpha': rgb, a = c * np.array([1.0, 0.3, 0.4], np.float32), c           # 透過 (色は関係ない)
    elif style == 'black': rgb, a = np.repeat(1 - c, 3, -1), np.ones_like(c)              # 白地に黒
    else: rgb, a = np.repeat(c, 3, -1), np.ones_like(c)                                   # 黒地に白
    return np.concatenate([rgb, a], -1).astype(np.float16)


def moments(fn, n=1600):
    c = (np.arange(n) + 0.5) / n * 2 - 1
    x, y = np.meshgrid(c, c)
    s = fn(x, y)
    return s.mean() * 4, x[s].mean(), y[s].mean()


def reference_kernel(p, fn, rot, reach_cap=2.0):
    R, nb = p['area'][2], p['area'][3]
    area, cx, cy = moments(fn)
    unit = np.sqrt(area / np.pi)
    # いちばん遠い所が上限を超える形は縮む (プラグインと同じ決まり)
    c = (np.arange(1600) + 0.5) / 800 - 1
    gx, gy = np.meshgrid(c, c)
    far = np.hypot(gx - cx, gy - cy)[fn(gx, gy)].max() / unit
    if far > reach_cap: unit *= far / reach_cap
    cs, sn = np.cos(-rot), np.sin(-rot)
    y, x = np.mgrid[-R:R + 1, -R:R + 1].astype(np.float32)
    k = np.zeros(x.shape + (3,))
    sub = [(a + 0.5) / 3 - 0.5 for a in range(3)]
    for oy in sub:
        for ox in sub:
            qx, qy = x + ox, y + oy
            ux, uy = cs * qx - sn * qy, sn * qx + cs * qy
            shapes = {}
            for i in range(nb):
                rho0 = p['band_a'][i][0]
                for ch in range(3):
                    lit = p['band_d'][i][ch] > 0 or p['band_f'][i][ch] > 0
                    if not lit: continue
                    key = (i, p['band_b'][i][ch])
                    if key in shapes:  # 大きさが同じ色は使い回す
                        body, flat = shapes[key]
                        k[..., ch] += (body * p['band_d'][i][ch] + flat * p['band_f'][i][ch]) / 9
                        continue
                    rho1 = 1.0 / np.sqrt(p['band_b'][i][ch])
                    body = np.zeros(x.shape)
                    e = np.exp(np.linspace(np.log(rho0), np.log(rho1), 33))
                    for a, b in zip(e[:-1], e[1:]):
                        m = np.sqrt(a * b)
                        body += fn(ux / m * unit + cx, uy / m * unit + cy) * (1 / a**2 - 1 / b**2)
                    flat = fn(ux / rho1 * unit + cx, uy / rho1 * unit + cy).astype(np.float64)
                    shapes[key] = body, flat
                    k[..., ch] += (body * p['band_d'][i][ch] + flat * p['band_f'][i][ch]) / 9
    return k


def make_emu():
    e = Emu(NEW)
    e.init()
    e.host_layers = {}
    e.images = {}
    e.map_content = lambda role, w, h: e.images[role[len('res:image:'):]]
    return e


def put(e, path, img):
    e.images[path] = img
    e.image_sizes[path] = (img.shape[1], img.shape[0])
    e.vfs[path] = img.tobytes()[::97]  # 日時の代わりに中身で見分ける


def frame(e, settings, **kw):
    e.tracing = True
    e.trace = []
    e.run_frame(settings, **kw)
    return e.trace


def convolved(e, tr, content=None):
    src = next(i for i, v in enumerate(tr) if v['op'] == 'dispatch' and v['cs'] == 'cs_iris_source')
    out = next(i for i, v in enumerate(tr) if v['op'] == 'dispatch' and v['cs'] == 'cs_iris_output')
    p = parse_cb(tr[out]['cb'])
    a = replay.replay(e, content=content, read=tr[src]['srv'][0], upto=src + 1)[..., :3].astype(np.float64)
    x0, y0, x1, y1 = p['rect']
    inside = np.zeros(a.shape[:2], bool)
    inside[max(y0, 0):max(y1, 0), max(x0, 0):max(x1, 0)] = True
    a = np.where(inside[..., None], a, 0.0)
    g = replay.replay(e, content=content, read=tr[out]['uav'][0], upto=out + 1)[..., :3].astype(np.float64)
    return p, a, g


def main():
    e = make_emu()
    bad = 0

    def report(ok, *info):
        nonlocal bad
        print('OK ' if ok else 'NG ', *info, flush=True)
        bad += not ok

    base = {'グロー::種類': 2, '絞り::形': 1}
    cases = [
        ('heart', 'alpha', {'半径': 60.0}, dict(w=240, h=160)),
        ('heart', 'black', {'半径': 60.0, '絞り::回転': 35.0, '絞り::輪郭のくっきり': 60.0}, dict(w=240, h=160, is_filter=True)),
        ('star', 'white', {'半径': 90.0}, dict(w=260, h=180, is_filter=True)),
        ('star', 'alpha', {'半径': 60.0, '絞り::輪郭のくっきり': 100.0, '絞り::回転': -20.0}, dict(w=240, h=160)),
        ('ring', 'alpha', {'半径': 60.0}, dict(w=200, h=200, is_filter=True)),
        ('ring', 'black', {'半径': 60.0, '絞り::輪郭のくっきり': 40.0}, dict(w=200, h=200, is_filter=True)),
        ('moon', 'white', {'半径': 70.0, '絞り::輪郭のくっきり': 30.0}, dict(w=240, h=180, is_filter=True)),
        ('dots', 'alpha', {'半径': 60.0}, dict(w=240, h=180, is_filter=True)),
        ('heart', 'alpha', {'半径': 60.0, '半径の倍率R': 1.5, '半径の倍率B': 0.6, '絞り::輪郭のくっきり': 50.0}, dict(w=240, h=160, is_filter=True)),
        ('heart', 'alpha', {'半径': 60.0, '品質::ぼかし': 0, 'レンズダート::種類': 1, '色収差': 3, '色収差のずれ': 8.0}, dict(w=240, h=160)),
    ]
    for name, style, st, kw in cases:
        path = f'C:\\形\\{name}_{style}.png'
        put(e, path, as_image(coverage(SHAPES[name]), style))
        tr = frame(e, dict(base, **{'絞り::形の画像': path}, **st), **kw)
        used = [v['cs'] for v in tr if v['op'] == 'dispatch']
        if 'cs_iris_kernel_image' not in used or 'cs_iris_kernel' in used:
            report(False, name, '画像の核のパスが無い', used, e.log); continue
        p, a, g = convolved(e, tr)
        ref = convolve(a, reference_kernel(p, SHAPES[name], np.deg2rad(st.get('絞り::回転', 0.0))), p['energy'][:3])
        peak = ref.max()
        err = np.abs(g - ref)
        final = replay.replay(e)
        lit = ref > 0.02 * peak
        info = dict(fft=p['fft'][:2], extent=p['area'][2], max_err=round(float(err.max() / peak), 5),
                    mean_err=round(float(err[lit].mean() / ref[lit].mean()), 5), nan=int(np.isnan(final).sum()), log=e.log)
        report(info['max_err'] < 0.02 and info['mean_err'] < 0.01 and info['nan'] == 0 and not e.log, name, style, st, info)

    # 読み直し: 同じ画像は 1 回だけ。中身が変わったら読み直す。丸みだけの変更は読み直さない
    path = 'C:\\形\\cache.png'
    put(e, path, as_image(coverage(heart), 'alpha'))
    st = dict(base, **{'絞り::形の画像': path, '半径': 60.0})
    n0 = len(e.map_reads)
    screen = dict(w=200, h=150, is_filter=True)  # 画面全体なら、形が変わっても絵の大きさは同じ (1.8.2)
    for _ in range(3): frame(e, st, **screen)
    frame(e, dict(st, **{'絞り::丸み': 50.0}), **screen)
    one = replay.replay(e)
    report(len(e.map_reads) - n0 == 1, '同じ画像は 1 回だけ読む', len(e.map_reads) - n0)
    copies = [c for c in e.host_calls if c[0] == 'copy']
    report(not copies, '2 回目からは本体に画像を読ませない', copies)
    put(e, path, as_image(coverage(star), 'alpha'))
    frame(e, dict(st, **{'絞り::丸み': 50.0}), **screen)
    report(len(e.map_reads) - n0 == 2 and np.abs(replay.replay(e) - one).max() > 1e-3, '画像が変わったら読み直す')

    # 丸み 100% = 円 (多角形の丸み 100% とほぼ同じ)、多角形の画像 = 羽根の数の絞りとほぼ同じ
    def picture(s, **kw):
        frame(e, s, **kw)
        return replay.replay(e)[..., :3].astype(np.float64)
    kw = dict(w=240, h=160, is_filter=True)
    a = picture(dict(st, **{'絞り::丸み': 100.0}), **kw)
    b = picture({'グロー::種類': 2, '半径': 60.0, '絞り::丸み': 100.0}, **kw)
    report(np.abs(a - b).max() < 0.004, '丸み 100% は円', float(np.abs(a - b).max()))
    hexagon = lambda x, y: np.hypot(x, y) < 0.9 * np.cos(np.pi / 6) / np.cos((((np.arctan2(y, x) + np.pi / 2) / (np.pi / 3)) % 1 - 0.5) * np.pi / 3)
    put(e, 'C:\\hex.png', as_image(coverage(hexagon), 'alpha'))
    a = picture(dict(base, **{'絞り::形の画像': 'C:\\hex.png', '半径': 60.0}), **kw)
    b = picture({'グロー::種類': 2, '半径': 60.0}, **kw)
    report(np.abs(a - b).max() < 0.004, '6 角形の画像 = 羽根 6 枚', float(np.abs(a - b).max()))

    # 使えない画像 → 多角形と同じ画。理由を 1 回だけログに出す
    put(e, 'C:\\blank.png', np.ones((50, 60, 4), np.float16))
    for path, want_log in (('', False), ('C:\\blank.png', True)):
        a = picture(dict(base, **{'絞り::形の画像': path, '半径': 60.0}), **kw)
        report(np.array_equal(a, b) and bool(e.log) == want_log, '使えない画像は多角形', repr(path), e.log)
    # 種類が絞りでなければ画像に触らない
    n1 = len(e.map_reads)
    frame(e, {'グロー::種類': 0, '絞り::形': 1, '絞り::形の画像': 'C:\\none.png'}, w=200, h=150)
    report(len(e.map_reads) == n1 and not [c for c in e.host_calls if c[0] == 'copy'], '指数・ガウスでは画像を読まない')
    # 同じ場面に 10 種類の形 (覚えておく数より多い) があっても正しい
    e = make_emu()  # 偽の本体のメモリは解放されないので作り直す
    imgs = []
    for i in range(10):  # 形ごとに画像と表を覚える
        ph = f'C:\\many{i}.png'
        put(e, ph, as_image(coverage(lambda x, y, n=3 + i: star(x, y, n, 0.6), 96), 'alpha'))
        imgs.append((ph, picture(dict(base, **{'絞り::形の画像': ph, '半径': 60.0}), w=160, h=120, is_filter=True)))
    same = all(np.array_equal(im, picture(dict(base, **{'絞り::形の画像': ph, '半径': 60.0}), w=160, h=120, is_filter=True)) for ph, im in imgs)
    distinct = all(np.abs(imgs[i][1] - imgs[i + 1][1]).max() > 1e-4 for i in range(9))
    report(same and distinct, '10 種類の形を切り替えても同じ画に戻る')
    print(f'{bad} NG')
    return bad


if __name__ == '__main__':
    sys.exit(1 if main() else 0)
