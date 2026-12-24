"""1.5.0 の絞り (アイリス) が計算どおりかを、疑似 GPU (lavapipe) で確かめる。

本体の .auf2 を疑似 GPU で動かして記録したパスを lavapipe で流し、
  1. 段 j の画像 (FFT に入る前) と、FFT のたたみ込みの結果 (cs_iris_output が書いたもの) を読み出す
  2. 定数 (cbuffer IrisParams) から核を numpy (倍精度) で作り直し、段 j の画像と「ふつうのたたみ込み」をする
     (折り返しの無い大きさで。核の合計は帯の光の量に合わせる = シェーダと同じ)
  3. 2 つを比べる (GPU は float32 の FFT・float16 で保存するので、明るさの 0.3% までの差は許す)
あわせて、出力全体に NaN (作業用テクスチャの書いていない所を読んだ印) が無いことも見る。

使い方: LUMINA_NEW=... python3 iris_check.py [件数]
"""
import os, sys, struct, random
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu
import replay

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')


def parse_cb(cb):
    b = cb + b'\0' * max(0, 2320 - len(cb))
    i4 = lambda o: struct.unpack('<4i', b[o:o + 16])
    f4 = lambda o: struct.unpack('<4f', b[o:o + 16])
    p = {'fft': i4(0), 'area': i4(16), 'flags': i4(32), 'rect': i4(48), 'shape': f4(64), 'phase': f4(80), 'energy': f4(96),
         'wide': f4(112), 'ca': f4(128), 'edge': f4(144)}
    p['band_a'] = [f4(160 + 16 * k) for k in range(16)]
    p['band_b'] = [f4(416 + 16 * k) for k in range(16)]
    p['band_d'] = [f4(672 + 16 * k) for k in range(16)]
    p['band_f'] = [f4(928 + 16 * k) for k in range(16)]  # 1.5.1 輪郭のくっきり
    # 1.10.0: 重なりの数を決めた形と、細かい段での計算
    p['step_a'] = [f4(1184 + 16 * k) for k in range(32)]
    p['step_f'] = [f4(1696 + 16 * k) for k in range(32)]
    p.update(line_in=i4(2208), line_out=i4(2224), fine=f4(2240), map=f4(2256), mid=f4(2272), uv1=f4(2288), uv2=f4(2304))
    return p


def kernel(p, span=None, m=(1.0, 0.0, 0.0, 1.0)):
    """iris.hlsl の kernel_pixel と同じ式 (倍精度)。戻り値 (2R+1, 2R+1, 3)、中心が [R, R]。
    span = (左, 右, 上, 下) なら、中心からその範囲だけ (中心は [上, 左])。m = 画素のずれ → 形を測るときのずれ"""
    R = p['area'][2]
    left, right, up, down = span or (R, R, R, R)
    nb = p['area'][3]
    ns = int(p['edge'][1])
    sector, apothem, scale, rnd = p['shape']
    phase = p['phase'][0]
    def at(x, y):
        r = np.hypot(x, y)
        u = (np.arctan2(y, x) - phase) / sector
        u -= np.floor(u)
        psi = (u - 0.5) * sector
        b = (1.0 - rnd) * apothem / np.cos(psi) + rnd
        rn = np.where(r > 0, r * scale / b, 0.0)
        k = np.zeros(x.shape + (3,))
        for i in range(nb):
            m = np.maximum(p['band_a'][i][0], rn)
            inv = 1.0 / (m * m)
            for c in range(3):
                k[..., c] += np.maximum(inv - p['band_b'][i][c], 0.0) * p['band_d'][i][c]
                if p['edge'][0] > 0.5:  # 輪郭のくっきり (1.5.1): 帯の外側の大きさ ρ1 の平らな形
                    k[..., c] += np.where(rn * rn * p['band_b'][i][c] < 1.0, p['band_f'][i][c], 0.0)
        for i in range(ns):  # 数を決めて重ねる形 (1.10.0)
            for c in range(3):
                k[..., c] += np.where(rn * rn * p['step_a'][i][c] < 1.0, p['step_f'][i][c], 0.0)
        return k
    y, x = np.mgrid[-up:down + 1, -left:right + 1].astype(np.float64)
    mx, my = lambda x, y: m[0] * x + m[1] * y, lambda x, y: m[2] * x + m[3] * y
    k = at(mx(x, y), my(x, y))
    near = np.hypot(mx(x, y), my(x, y)) < 6.0
    if p['edge'][0] > 0.5 or ns > 0:  # 輪郭のくっきりの平らな形の縁も 4x4 で平均 (シェーダと同じ)
        r0 = np.hypot(mx(x, y), my(x, y))
        u = (np.arctan2(my(x, y), mx(x, y)) - p['phase'][0]) / p['shape'][0]
        u -= np.floor(u)
        b = (1.0 - p['shape'][3]) * p['shape'][1] / np.cos((u - 0.5) * p['shape'][0]) + p['shape'][3]
        rn = np.where(r0 > 0, r0 * p['shape'][2] / b, 0.0)
        for i in range(nb):
            for c in range(3):
                if p['band_f'][i][c] > 0: near |= np.abs(rn - 1.0 / np.sqrt(p['band_b'][i][c])) < 2.5
        for i in range(ns):
            for c in range(3):
                if p['step_f'][i][c] > 0: near |= np.abs(rn - 1.0 / np.sqrt(p['step_a'][i][c])) < 2.5
    xn, yn = x[near], y[near]  # 縁の画素だけを 16 点で
    acc = np.zeros((len(xn), 3))
    for a in range(4):
        for bb in range(4):
            sx, sy = xn + (bb + 0.5) / 4 - 0.5, yn + (a + 0.5) / 4 - 0.5
            acc += at(mx(sx, sy), my(sx, sy))
    k[near] = acc / 16.0
    return k


def convolve(img, k, energy):
    """img (h, w, 3) と核 (2R+1)^2 のふつうのたたみ込み (同じ大きさで切り出す)。核の合計を energy に合わせる"""
    h, w = img.shape[:2]
    R = (k.shape[0] - 1) // 2
    H, W = h + 2 * R, w + 2 * R
    out = np.zeros((h, w, 3))
    for c in range(3):
        s = k[..., c].sum()
        g = energy[c] / s if s > 1e-30 else 0.0
        F = np.fft.rfft2(img[..., c], (H, W)) * np.fft.rfft2(k[..., c], (H, W))
        full = np.fft.irfft2(F, (H, W))
        out[..., c] = full[R:R + h, R:R + w] * g
    return np.maximum(out, 0.0)


def check(emu, settings, **kw):
    emu.tracing = True
    emu.trace = []
    emu.run_frame(settings, **kw)
    tr = emu.trace
    idx_src = next((i for i, e in enumerate(tr) if e['op'] == 'dispatch' and e['cs'] == 'cs_iris_source'), None)
    idx_out = next((i for i, e in enumerate(tr) if e['op'] == 'dispatch' and e['cs'] == 'cs_iris_output'), None)
    if idx_src is None or idx_out is None:
        return None, '絞りのパスが無い'
    lv = tr[idx_src]['srv'][0]
    res = tr[idx_out]['uav'][0]
    p = parse_cb(tr[idx_out]['cb'])
    a = replay.replay(emu, read=lv, upto=idx_src + 1)[..., :3].astype(np.float64)
    # 光の元の範囲 (ir_rect) の外は、シェーダは読まずに 0 とする (S16 で書いていないことがある = NaN)。
    # 範囲の中に NaN があれば、書いていない所を読んでいる
    x0, y0, x1, y1 = p['rect']
    inside = np.zeros(a.shape[:2], bool)
    inside[max(y0, 0):max(y1, 0), max(x0, 0):max(x1, 0)] = True
    nan_inside = int(np.isnan(a[inside]).sum())
    outside_nonzero = int((np.nan_to_num(a[~inside], nan=0.0) != 0).sum())
    a = np.where(inside[..., None], a, 0.0)
    g = replay.replay(emu, read=res, upto=idx_out + 1)[..., :3].astype(np.float64)
    final = replay.replay(emu)
    ref = convolve(a, kernel(p), p['energy'][:3])
    peak = max(ref.max(), 1e-12)
    err = np.abs(g - ref)
    bad = err > 3e-3 * peak + 2e-3 * np.abs(ref)
    info = dict(level_size=a.shape[:2][::-1], fft=p['fft'][:2], extent=p['area'][2], bands=p['area'][3], peak=peak,
                max_err=float(err.max() / peak), bad=int(bad.sum()), nan=int(np.isnan(final).sum()), nan_in_rect=nan_inside,
                lit_outside_rect=outside_nonzero,
                passes=[e['cs'] for e in tr if e['op'] == 'dispatch'].count('cs_iris_output'))
    ok = info['bad'] == 0 and info['nan'] == 0 and np.isfinite(g).all() and nan_inside == 0 and outside_nonzero == 0 and peak > 0
    return ok, info


if __name__ == '__main__':
    e = Emu(NEW)
    e.init()
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 12
    rng = random.Random(7)
    fixed = [
        ({'グロー::種類': 2, '半径': 60.0}, dict(w=320, h=180)),
        ({'グロー::種類': 2, '半径': 200.0, '絞り::羽根の数': 5.0, '絞り::回転': 17.0}, dict(w=400, h=240, is_filter=True)),
        ({'グロー::種類': 2, '半径': 30.0, '絞り::羽根の数': 3.0, '絞り::丸み': 40.0}, dict(w=200, h=120)),
        ({'グロー::種類': 2, '半径': 120.0, '半径の倍率R': 1.5, '半径の倍率B': 0.6, 'ティント': 4}, dict(w=256, h=256, is_filter=True)),
        ({'グロー::種類': 2, '半径': 150.0, '色収差': 2, '色収差のずれ': 20.0}, dict(w=300, h=200, is_filter=True)),
        ({'グロー::種類': 2, '半径': 150.0, '色収差': 3, '色収差のずれ': 15.0, 'レンズダート::種類': 1}, dict(w=300, h=200, is_filter=True)),
        ({'グロー::種類': 2, '半径': 90.0, '縦横比': 1.6, '角度': 30.0, '筋::有効': 1, '筋::強さ': 1.0}, dict(w=320, h=200)),
        ({'グロー::種類': 2, '半径': 400.0, 'ダウンサンプリング': 2, '品質::ぼかし': 0}, dict(w=480, h=270, is_filter=True)),
        ({'グロー::種類': 2, '半径': 80.0, '絞り::羽根の数': 8.0, '絞り::丸み': 100.0}, dict(w=640, h=360, is_filter=True)),
        # 輪郭のくっきり (1.5.1)
        ({'グロー::種類': 2, '半径': 100.0, '絞り::輪郭のくっきり': 30.0}, dict(w=320, h=200, is_filter=True)),
        ({'グロー::種類': 2, '半径': 160.0, '絞り::羽根の数': 5.0, '絞り::輪郭のくっきり': 100.0}, dict(w=400, h=240, is_filter=True)),
        ({'グロー::種類': 2, '半径': 50.0, '絞り::羽根の数': 3.0, '絞り::回転': 40.0, '絞り::輪郭のくっきり': 70.0}, dict(w=240, h=160)),
        ({'グロー::種類': 2, '半径': 120.0, '半径の倍率R': 1.5, '半径の倍率B': 0.6, '絞り::輪郭のくっきり': 60.0}, dict(w=256, h=256, is_filter=True)),
        ({'グロー::種類': 2, '半径': 150.0, '色収差': 3, '色収差のずれ': 15.0, 'レンズダート::種類': 1, '絞り::輪郭のくっきり': 50.0}, dict(w=300, h=200, is_filter=True)),
        # 重なりの数 (1.10.0)
        ({'グロー::種類': 2, '半径': 100.0, '絞り::輪郭のくっきり': 100.0, '絞り::重なりの数': 5.0}, dict(w=320, h=200, is_filter=True)),
        ({'グロー::種類': 2, '半径': 160.0, '絞り::輪郭のくっきり': 60.0, '絞り::重なりの数': 15.0, '絞り::重なりの間隔': 0.0}, dict(w=400, h=240)),
        ({'グロー::種類': 2, '半径': 120.0, '半径の倍率R': 1.5, '半径の倍率B': 0.6, '絞り::輪郭のくっきり': 50.0, '絞り::重なりの数': 32.0,
          '絞り::重なりの間隔': 100.0, 'レンズダート::種類': 1}, dict(w=256, h=256, is_filter=True)),
        ({'グロー::種類': 2, '半径': 80.0, '絞り::重なりの数': 1.0, '縦横比': 1.4, '角度': 20.0}, dict(w=240, h=160)),
    ]
    cases = list(fixed)
    for i in range(max(0, n - len(fixed))):
        s = {'グロー::種類': 2, '半径': rng.choice([10.0, 45.0, 100.0, 260.0, 700.0]), '絞り::羽根の数': float(rng.randint(3, 16)),
             '絞り::丸み': rng.choice([0.0, 25.0, 70.0]), '絞り::回転': rng.uniform(-180, 180), '減衰': rng.choice([1.0, 2.0, 3.0]),
             '品質::ぼかし': rng.choice([0, 1, 2])}
        if rng.random() < 0.3: s['ダウンサンプリング'] = rng.choice([1, 2])
        if rng.random() < 0.3: s['色収差'] = rng.choice([1, 2, 3]); s['色収差のずれ'] = 12.0; s['色収差の強さ'] = 30.0
        if rng.random() < 0.3: s['レンズダート::種類'] = 1
        if rng.random() < 0.5: s['絞り::輪郭のくっきり'] = rng.choice([10.0, 45.0, 100.0])
        cases.append((s, dict(w=rng.choice([160, 320, 512]), h=rng.choice([90, 200, 300]), is_filter=rng.random() < 0.5)))
    bad = 0
    for s, kw in cases:
        ok, info = check(e, s, **kw)
        print('OK ' if ok else 'NG ', s, kw, info)
        if not ok: bad += 1
    print(f'{bad}/{len(cases)} NG')
