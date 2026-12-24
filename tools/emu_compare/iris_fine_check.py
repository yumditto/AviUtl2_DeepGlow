"""1.10.0 の「絞り::解像度」(1/2・フル) と「重なりの数・間隔」が式どおりかを、疑似 GPU (lavapipe) で確かめる。

本体の .auf2 を疑似 GPU で動かして記録したパスを lavapipe で流し、途中の画像を読んで比べる。
  1. FFT のたたみ込みの結果 (最後の cs_fine_fft が書いたもの) = 段の画像と核の「ふつうのたたみ込み」
     核は定数から numpy (倍精度) で作り直す。FFT の大きさも別 (折り返しの無い大きさ)
  2. 合わせた結果 (cs_fine_merge) = その光 (色収差のずれを付けて読む) + 内側の段の光。広い光も同じ
  3. 出力全体に NaN (書いていない所を読んだ印) が無い。解像度を変えても、画面全体の明るさはほぼ同じ (自動と比べる)
  4. 重なりの数・間隔・解像度を変えても、出る光の量 (リニアの合計) は変わらない
  5. 大きいテクスチャを作れないときは、1 段ずつ粗くして (最後は自動の細かさで) 同じコマを描く。次のコマからは失敗しない

使い方: LUMINA_NEW=... python3 iris_fine_check.py [何分割の何番目か (例 0/4)]
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay
from iris_check import parse_cb, kernel
from iris_shape_check import SHAPES, as_image, coverage, moments

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')


def shape_kernel(p, span, m, fn):
    """画像の形の核を、表を使わずに形の式から作る (iris_shape_check の reference_kernel と同じ考え方。画素のずれは m で直す)"""
    left, right, up, down = span
    area, cx, cy = moments(fn)
    unit = np.sqrt(area / np.pi)
    y, x = np.mgrid[-up:down + 1, -left:right + 1].astype(np.float32)
    k = np.zeros(x.shape + (3,))
    rot = p['phase'][0]
    cs, sn = np.cos(-rot), np.sin(-rot)
    nb, ns = p['area'][3], int(p['edge'][1])
    sub = [(a + 0.5) / 4 - 0.5 for a in range(4)]
    for oy in sub:
        for ox in sub:
            qx, qy = m[0] * (x + ox) + m[1] * (y + oy), m[2] * (x + ox) + m[3] * (y + oy)
            ux, uy = cs * qx - sn * qy, sn * qx + cs * qy
            shape = lambda rho: fn(ux / rho * unit + cx, uy / rho * unit + cy).astype(np.float64)
            for i in range(nb):
                rho0, rho1 = p['band_a'][i][0], 1.0 / np.sqrt(p['band_b'][i][1])
                e = np.exp(np.linspace(np.log(rho0), np.log(rho1), 25))
                body = sum(shape(np.sqrt(a * b)) * (1 / a**2 - 1 / b**2) for a, b in zip(e[:-1], e[1:])) if rho1 > rho0 else 0.0
                flat = shape(rho1) if p['edge'][0] > 0.5 else 0.0
                for c in range(3): k[..., c] += (body * p['band_d'][i][c] + flat * p['band_f'][i][c]) / 16
            for i in range(ns):
                flat = shape(1.0 / np.sqrt(p['step_a'][i][1]))
                for c in range(3): k[..., c] += flat * p['step_f'][i][c] / 16
    return k


def bilinear(img, x, y):
    """画素の位置 (中心が +0.5) x, y を線形補間で読む (外は 0)。位置は D3D11 と同じ 1/256 刻み"""
    h, w = img.shape[:2]
    big = np.zeros((h + 2, w + 2) + img.shape[2:])
    big[1:-1, 1:-1] = img
    fx, fy = np.asarray(x) - 0.5, np.asarray(y) - 0.5
    ix, iy = np.floor(fx), np.floor(fy)
    tx, ty = np.round((fx - ix) * 256) / 256, np.round((fy - iy) * 256) / 256
    at = lambda i, j: big[np.clip(j + 1, 0, h + 1).astype(int), np.clip(i + 1, 0, w + 1).astype(int)]
    ext = (...,) + (None,) * (img.ndim - 2)
    return (at(ix, iy) * (1 - tx)[ext] + at(ix + 1, iy) * tx[ext]) * (1 - ty)[ext] + (at(ix, iy + 1) * (1 - tx)[ext] + at(ix + 1, iy + 1) * tx[ext]) * ty[ext]


def check(e, settings, fn=None, content=None, **kw):
    e.tracing = True
    e.trace = []
    e.run_frame(settings, **kw)
    tr = e.trace
    find = lambda pred: [i for i, v in enumerate(tr) if v['op'] == 'dispatch' and pred(v)]
    ker = find(lambda v: v['cs'].startswith('cs_fine_kernel'))
    if not ker: return None, '細かい段で計算していない'
    ffts = find(lambda v: v['cs'] == 'cs_fine_fft')
    src = next(i for i in ffts if parse_cb(tr[i]['cb'])['flags'][0] == 4)
    last = next(i for i in ffts if parse_cb(tr[i]['cb'])['flags'][0] & 8)
    mul = find(lambda v: v['cs'] == 'cs_fine_multiply')[0]
    mer = find(lambda v: v['cs'] == 'cs_fine_merge')[0]
    read = lambda h, i: replay.replay(e, content=content, read=h, upto=i + 1)[..., :3].astype(np.float64)
    pk, ps, pl, pm, pg = (parse_cb(tr[i]['cb']) for i in (ker[0], src, last, mer, mul))
    # 光の元 (範囲の中だけ)
    sw, x0, y0 = ps['line_in'][1], ps['line_in'][2], ps['line_in'][3]
    sh = tr[src]['groups'][1]
    a = read(tr[src]['srv'][0], src)[y0:y0 + sh, x0:x0 + sw]
    nan_in = int(np.isnan(a).sum())
    # 核 (中心は画素 (left, up)) と、ふつうのたたみ込み
    left, up, kw_, kh = pk['line_in']
    span = (left, kw_ - left - 1, up, kh - up - 1)
    k = shape_kernel(pk, span, pk['map'], fn) if fn else kernel(pk, span, pk['map'])
    drawn = read(tr[ker[0]]['uav'][0], ker[0])[:kh, :kw_]
    kernel_err = float(np.abs(drawn - k).max() / k.max())
    rx0, ry0, rx1, ry1 = pm['rect']
    H, W = sh + kh - 1, sw + kw_ - 1
    ref = np.zeros((ry1 - ry0, rx1 - rx0, 3))
    for c in range(3):
        g = pg['fine'][1] if pg['fine'][1] > 0 else (pg['energy'][c] / k[..., c].sum() if k[..., c].sum() > 0 else 0.0)
        full = np.fft.irfft2(np.fft.rfft2(a[..., c], (H, W)) * np.fft.rfft2(k[..., c], (H, W)), (H, W)) * g
        # full の番号 = 届く所 - 光の元の端 + left
        ys, xs = np.arange(ry0, ry1) - y0 + up, np.arange(rx0, rx1) - x0 + left
        ref[..., c] = full[np.ix_(ys, xs)]
    ref = np.maximum(ref, 0.0)
    got = read(tr[last]['uav'][0], last)
    peak = max(ref.max(), 1e-12)
    err = np.abs(got - ref)
    noise = float((err - ref * 2.0 ** -10).max() / peak)  # 半精度にするときの切り捨てを引いた誤差
    # 合わせた結果
    t = tr[mer]
    out = read(t['uav'][0], mer)
    h, w = pm['area'][1], pm['area'][0]
    flags = pm['flags'][0]
    y, x = np.mgrid[0:h, 0:w] + 0.5
    want = np.zeros((h, w, 3))
    want[ry0:ry1, rx0:rx1] = got
    if flags & 4:
        ca = pm['ca']
        dr, db = ((ca[0], ca[1]), (ca[2], ca[3])) if flags & 2 else (((x - ca[2]) * ca[0], (y - ca[3]) * ca[0]), ((x - ca[2]) * ca[1], (y - ca[3]) * ca[1]))
        want[..., 0] = bilinear(got[..., 0], x - rx0 - dr[0], y - ry0 - dr[1])
        want[..., 2] = bilinear(got[..., 2], x - rx0 + db[0], y - ry0 + db[1])
    wide = want * np.array(pm['wide'][:3])
    ux, uy = x, y
    if flags & 16:
        m, mid = pm['map'], pm['mid']
        px, py = x - mid[0], y - mid[1]
        ux, uy = m[0] * px + m[1] * py + mid[2], m[2] * px + m[3] * py + mid[3]
    def read_uv(tex, uv): return bilinear(tex, (ux * uv[0] + uv[2]) * tex.shape[1], (uy * uv[1] + uv[3]) * tex.shape[0])
    if flags & 8:
        inner = read(t['srv'][1], mer)
        want += read_uv(inner, pm['uv1']) if flags & 16 else inner
    if flags & 32: wide += read_uv(read(t['srv'][2], mer), pm['uv2'])
    merge_err = float((np.abs(out - want) - want * 2.0 ** -10).max() / peak)
    wide_err = 0.0
    if flags & 1: wide_err = float((np.abs(read(t['uav'][1], mer) - wide) - wide * 2.0 ** -10).max() / peak)
    final = replay.replay(e, content=content)
    # 自動の細かさと、全体の明るさ (リニアに近い形で比べるため、光だけの表示の値の平均)
    mean = float(final[..., :3].mean())
    e.trace = []
    e.run_frame({**settings, '絞り::解像度': 0}, **kw)
    auto = float(replay.replay(e, content=content)[..., :3].mean())
    nan = int(np.isnan(final).sum())
    # 核: 形の縁がちょうど 16 点のどれかに重なる画素は、単精度と倍精度で 1 点ぶん違うことがある。画像の形は表 (1024 × 512) を引く分だけ違う
    # 合わせた結果: 作業空間から読むとき (flags & 16) は、1/256 画素の丸めが単精度と倍精度で違うことがある
    ok = (nan == 0 and nan_in == 0 and noise < (0.02 if fn else 2e-5) and merge_err < (2e-3 if flags & 16 else 1e-4) and wide_err < 1e-4 and
          (fn is not None or kernel_err < 4e-3) and ref.max() > 0 and abs(mean / auto - 1) < 0.03)
    return ok, dict(size=(w, h), fft=pg['fft'][:2], whole=pg['fine'][1] == 0, kernel=(kw_, kh), flags=flags, peak=round(float(peak), 4), kernel_err=f'{kernel_err:.1e}',
                    noise=f'{noise:.1e}', merge=f'{merge_err:.1e}', wide=f'{wide_err:.1e}', nan=nan + nan_in, mean=round(mean / auto, 4))


def few_dots(role, w, h):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    rgb = np.zeros((h, w, 3), np.float32)
    for cx, cy, r, c in ((0.5, 0.5, 4, (1, 0.8, 0.5)), (0.42, 0.55, 2, (0.4, 0.7, 1)), (0.6, 0.45, 7, (0.5, 0.5, 0.5))):
        rgb += np.clip(r - np.hypot(x - cx * w, y - cy * h) + 0.5, 0, 1)[..., None] * np.array(c, np.float32)
    return np.concatenate([rgb, np.ones((h, w, 1), np.float32)], -1).astype(np.float16)


def light(e, s):
    """出る光の合計 (リニア)。グローのみの表示を sRGB から戻す"""
    e.tracing = True
    e.trace = []
    e.run_frame(s, w=1280, h=720, is_filter=True)
    v = replay.replay(e, content=few_dots)[..., :3].astype(np.float64)
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4).sum((0, 1))


def short_of_memory():
    """フルの FFT (2560x1536) を作れない GPU。戻り値 = 間違いの数"""
    s = {'グロー::種類': 2, '半径': 250.0, '絞り::輪郭のくっきり': 70.0, 'レンズダート::種類': 1}
    kw = dict(w=1920, h=1080, is_filter=True)
    def draw(e, detail):
        e.tracing = True
        e.trace = []
        e.run_frame({**s, '絞り::解像度': detail}, **kw)
        fft = [v['groups'] for v in e.trace if v['op'] == 'dispatch' and v['cs'] == 'cs_fine_fft']
        return replay.replay(e), len(fft), list(e.log)
    bad = 0
    for limit, same in ((40 << 20, 1), (20 << 20, 0)):  # 1/2 (1536x1024 = 24 MB) は作れる / 自動 (1024x1024 = 16 MB) だけ
        ref = Emu(NEW)
        ref.init()
        want, passes, _ = draw(ref, same)
        e = Emu(NEW)
        e.init()
        e.texture_limit = limit
        for frame in range(2):
            got, n, log = draw(e, 2)
            ok = np.array_equal(got, want) and n == passes and (frame > 0 or any('少し粗く計算する' in x for x in log))
            print('OK ' if ok else 'NG ', f'メモリ不足 (上限 {limit >> 20} MB) コマ {frame}: 解像度 {same} と同じ絵', f'cs_fine_fft={n}', log, flush=True)
            bad += not ok
    return bad


def main():
    part, parts = (int(v) for v in (sys.argv[1] if len(sys.argv) > 1 else '0/1').split('/'))
    e = Emu(NEW)
    e.init()
    e.host_layers = {}
    base = {'グロー::種類': 2, '半径': 100.0, '絞り::解像度': 2, '表示': 1, 'ディザ': 0}
    screen, obj = dict(w=960, h=540, is_filter=True), dict(w=900, h=420)
    cases = [
        ({}, screen), ({'絞り::輪郭のくっきり': 60.0}, screen), ({'絞り::輪郭のくっきり': 100.0, '絞り::羽根の数': 5.0, '絞り::回転': 17.0}, obj),
        ({'絞り::輪郭のくっきり': 70.0, '絞り::重なりの数': 5.0}, screen), ({'絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': 1.0}, obj),
        ({'絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': 15.0, '絞り::重なりの間隔': 0.0, '絞り::丸み': 30.0}, screen),
        ({'絞り::輪郭のくっきり': 50.0, '絞り::重なりの数': 32.0, '絞り::重なりの間隔': 100.0, '半径': 180.0}, screen),
        ({'絞り::重なりの数': 8.0, '半径': 60.0}, obj),
        # 半径の倍率・ティント・減衰
        ({'絞り::輪郭のくっきり': 60.0, '半径の倍率R': 1.5, '半径の倍率B': 0.6, 'ティント': 4}, screen),
        ({'絞り::輪郭のくっきり': 60.0, '半径の倍率R': 0.5, '半径の倍率B': 1.7, '絞り::重なりの数': 7.0, '減衰': 1.2}, obj),
        # 縦横比 (キャンバスの上で計算する)
        ({'絞り::輪郭のくっきり': 80.0, '縦横比': 1.5, '角度': 25.0}, screen), ({'絞り::輪郭のくっきり': 80.0, '縦横比': 0.4, '絞り::重なりの数': 4.0}, obj),
        ({'縦横比': 1.8, '角度': -40.0, '色収差': 2, '色収差のずれ': 25.0, 'レンズダート::種類': 1}, screen),
        ({'縦横比': 1.3, '角度': 70.0, '色収差': 3, '色収差のずれ': 18.0, '色収差の角度': 40.0, 'レンズダート::種類': 1, '絞り::輪郭のくっきり': 40.0}, obj),
        # 1/2・ダウンサンプリング
        ({'絞り::解像度': 1, '半径': 250.0, '絞り::輪郭のくっきり': 70.0}, dict(w=1920, h=1080, is_filter=True)),
        ({'絞り::解像度': 1, '縦横比': 0.7, '角度': 25.0, '半径': 300.0, 'レンズダート::種類': 1}, dict(w=1920, h=1080, is_filter=True)),
        ({'ダウンサンプリング': 1, '半径': 300.0, '絞り::輪郭のくっきり': 70.0}, dict(w=1920, h=1080, is_filter=True)),
        # 色収差・レンズダート (広い光)。小さい半径では、広い光に内側の段も入る
        ({'色収差': 2, '色収差のずれ': 25.0, 'レンズダート::種類': 1, '絞り::輪郭のくっきり': 60.0}, screen),
        ({'色収差': 3, '色収差のずれ': 18.0, 'レンズダート::種類': 1, '絞り::重なりの数': 5.0, '絞り::輪郭のくっきり': 60.0}, obj),
        ({'レンズダート::種類': 1, '半径': 14.0, '品質::ぼかし': 0}, dict(w=1300, h=500, is_filter=True)),
        ({'レンズダート::種類': 1, '半径': 14.0, '品質::ぼかし': 0, '縦横比': 1.3}, dict(w=1300, h=500, is_filter=True)),
        # 核が画像より大きい
        ({'半径': 1500.0, '絞り::輪郭のくっきり': 50.0}, screen), ({'半径': 1500.0, '絞り::輪郭のくっきり': 50.0, '縦横比': 1.6, '角度': 10.0}, screen),
        ({'半径': 3000.0}, dict(w=1280, h=300, is_filter=True)),
        # ほかの光と一緒・品質
        ({'筋::有効': 1, '光条::有効': 1, '光芒::有効': 1, '絞り::輪郭のくっきり': 60.0}, dict(w=961, h=541, is_filter=True)),
        ({'品質::ぼかし': 2, '絞り::輪郭のくっきり': 60.0, 'しきい値': 0.5}, obj), ({'品質::ぼかし': 0, '半径': 40.0}, dict(w=700, h=300)),
        ({'半径': 90.0, '光の元': -1, '絞り::輪郭のくっきり': 60.0}, obj),
        # 1 辺の分け方がいろいろ (512 の 1〜8 倍)
        ({'半径': 100.0}, dict(w=2100, h=200, is_filter=True)), ({'半径': 100.0}, dict(w=130, h=2700, is_filter=True)),
        ({'半径': 100.0}, dict(w=3300, h=140, is_filter=True)), ({'半径': 200.0}, dict(w=3300, h=140)),
    ]
    bad = 0
    for i, (s, kw) in enumerate(cases):
        if i % parts != part: continue
        ok, info = check(e, {**base, **s}, **kw)
        print('OK ' if ok else 'NG ', s, kw, info, flush=True)
        bad += not ok
    if part == 0:
        # 画像の形
        for name in ('heart', 'ring', 'star'):
            for s in ({'絞り::輪郭のくっきり': 80.0}, {'絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': 4.0, '縦横比': 1.4, '角度': 30.0}):
                img = as_image(coverage(SHAPES[name]), 'black')
                e.map_content = lambda role, w, h: img
                path = f'C:\\{name}.png'
                e.image_sizes[path] = (img.shape[1], img.shape[0])
                e.vfs[path] = img.tobytes()[::97]
                ok, info = check(e, {**base, '半径': 90.0, '絞り::形': 1, '絞り::形の画像': path, **s}, fn=SHAPES[name], **screen)
                print('OK ' if ok else 'NG ', name, s, info, flush=True)
                bad += not ok
    if part == parts // 2: bad += short_of_memory()
    if part == parts - 1:
        # 光の量。しきい値より弱い光を捨てないよう、半径は画面に収まる大きさ
        for extra in ({}, {'絞り::輪郭のくっきり': 100.0}, {'絞り::輪郭のくっきり': 40.0, '縦横比': 1.4, '角度': 30.0}, {'絞り::輪郭のくっきり': 70.0, '減衰': 1.0, '半径の倍率R': 0.5}):
            b = {**base, **extra, '半径': 90.0, '絞り::解像度': 0}
            want = light(e, b)
            for detail in (0, 2):
                for count, spacing in ((0, 50.0), (1, 50.0), (5, 0.0), (5, 100.0), (15, 50.0), (32, 20.0)):
                    if (detail, count) == (0, 0): continue
                    ratio = light(e, {**b, '絞り::解像度': detail, '絞り::重なりの数': float(count), '絞り::重なりの間隔': spacing}) / want
                    ok = np.abs(ratio - 1).max() < 0.012
                    print('OK ' if ok else 'NG ', '光の量', extra, f'解像度={detail} 数={count} 間隔={spacing}', np.round(ratio, 4), flush=True)
                    bad += not ok
    print(f'{bad} NG')


if __name__ == '__main__':
    main()
