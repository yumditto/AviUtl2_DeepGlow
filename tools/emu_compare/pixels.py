"""2 つの .auf2 の出力を、実際の画素で比べる (replay.py)。パスの組み方を変える軽量化の確認に使う。

  python3 -I tools/emu_compare/pixels.py random 1 200   # ランダムな組み合わせ (種 1、200 通り)
  python3 -I tools/emu_compare/pixels.py host 1 100     # 別のレイヤー・画像ファイルを使う場面
  python3 -I tools/emu_compare/pixels.py items          # 設定を 1 つずつ
  python3 -I tools/emu_compare/pixels.py objects 1 100  # オブジェクトの余白・輪郭・画像ベースグロー・色収差を重点的に

出力は R16G16B16A16_FLOAT。1 つでも違う画素があれば、その場面と最大の差・違う画素の数を出す。
PIXELS_PNG=dir を付けると、違った場面の 2 枚と差 (10 倍) を PNG で残す
"""
import os, sys, json, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from compare import Pair, streak_smooth
import replay

P = Pair(); A = P.a
P.a.tracing = True; P.b.tracing = True
ALL_ON = {'筋::有効': 1, '筋::強さ': 1.0, '光条::有効': 1, '光条::強さ': 1.0, '光芒::有効': 1, '光芒::強さ': 1.0,
          'レンズダート::種類': 1, 'ちらつき::種類': 1, '位置マスク::形': 2, '筋::瞬き': 50.0, '光条::瞬き': 50.0,
          'レンズダート::瞬き': 50.0, '色収差': 1, 'ティント': 4}
SKIP = {'プリセット::種類', '診断::ログ', 'GPU時間計測'}
KINDS = ('select', 'check', 'color2', 'track2')
keys = [k for k in A.items if k not in SKIP and A.items[k][0] in KINDS]

def values(k):
    t, it = A.items[k]
    if t == 'select': return [v for n, v in A.select_options(k)]
    if t == 'check': return [0, 1]
    if t == 'color2': return [0x000000, 0xff0000, 0x123456, 0xffffff]
    lo, hi, st = A.track_range(k); d = A.defaults[k]
    vs = {lo, hi, round(lo + (hi - lo) * 0.37 / st) * st, round((lo + (hi - lo) * 0.81) / st) * st}
    for f in (0.5, 1.5, 0.9):
        v = d * f
        if lo <= v <= hi: vs.add(round(v / st) * st)
    # 大きすぎる半径・余白は CPU では遅いので抑える
    if k in ('半径',): vs = {v for v in vs if v <= 400}
    return sorted(vs)

mode = sys.argv[1] if len(sys.argv) > 1 else 'random'
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
count = int(sys.argv[3]) if len(sys.argv) > 3 else 100
cases = []
if mode == 'items':
    for ctx_name, ctx in (('default', {}), ('all_on', ALL_ON)):
        for k in keys:
            for v in values(k):
                s = dict(ctx); s[k] = v
                cases.append((f'{ctx_name} {k}={v}', s, {'w': 200, 'h': 120}))
elif mode == 'objects':
    # オブジェクト (余白あり) で、余白の扱いに関わる設定を重点的に (S16 の確かめ)
    layers = {1: (300, 200), 2: (160, 90)}
    P.a.host_layers = layers; P.b.host_layers = layers
    for n in range(count):
        s = {}
        s['半径'] = rng.choice([3.0, 10.0, 40.0, 120.0, 300.0])
        s['光の元'] = rng.choice([0, 0, -1, 1, 2]); s['光の元::混ぜ方'] = rng.choice([1, 2, 3])
        s['光の元::輪郭の太さ'] = rng.choice([0.5, 3.0, 12.5, 50.0]); s['光の元::輪郭の位置'] = rng.choice([0, 1, 2])
        s['光の元::画像'] = rng.choice(['', 'x.jpg']); s['光の元::レイヤーの指定'] = rng.choice([0, 1])
        s['光の元::レイヤー'] = float(rng.choice([1, 2]))
        s['色収差'] = rng.choice([0, 1, 2]); s['色収差のずれ'] = rng.choice([1.0, 20.0, 200.0])
        for k in rng.sample(keys, rng.randint(0, 8)):
            if k not in s: s[k] = rng.choice(values(k))
        s['半径'] = min(float(s['半径']), 300.0)
        w = rng.choice([1, 7, 64, 97, 200]); h = rng.choice([1, 5, 51, 64, 120])
        cases.append((f'obj{n}', s, {'w': w, 'h': h, 'is_filter': False, 'time': rng.uniform(0, 30), 'index': rng.randint(0, 3)}))
elif mode in ('random', 'host'):
    if mode == 'host':
        layers = {1: (300, 200), 2: (160, 90), 4: (123, 157)}
        P.a.host_layers = layers; P.b.host_layers = layers
    paths = ['', 'C:\\img\\dirt.png', 'x.jpg']
    for n in range(count):
        s = dict(ALL_ON) if rng.random() < 0.5 else {}
        for k in rng.sample(keys, rng.randint(3, 20)):
            s[k] = rng.choice(values(k))
        if mode == 'host':
            s['入力::マスク'] = rng.choice([0, 1, 2]); s['マスクのレイヤーの指定'] = rng.choice([0, 1])
            s['マスクのレイヤー'] = float(rng.choice([-1, 0, 1, 2, 4, 6]))
            s['光の元'] = rng.choice([0, -1, 1, 2]); s['光の元::画像'] = rng.choice(paths)
            s['光の元::レイヤーの指定'] = rng.choice([0, 1]); s['光の元::レイヤー'] = float(rng.choice([-1, 0, 1, 2, 4, 6]))
            s['レンズダート::種類'] = rng.choice([0, 1, 2]); s['レンズダート::画像'] = rng.choice(paths)
        s['半径'] = min(float(s.get('半径', A.defaults['半径'])), 300.0)
        w = rng.choice([64, 200, 320, 97]); h = rng.choice([64, 120, 180, 51])
        cases.append((f'{mode}{n}', s, {'w': w, 'h': h, 'is_filter': rng.random() < 0.3, 'time': rng.uniform(0, 30),
                                        'index': rng.randint(0, 3)}))

png = os.environ.get('PIXELS_PNG')
if os.environ.get('SMOOTH_STREAK'):  # 1.8.1 で筋をなめらかに作る場面は違ってよいので除く
    n_all = len(cases); cases = [c for c in cases if not streak_smooth(c[1], A.defaults)]
    print(f'筋をなめらかに作る {n_all - len(cases)} 場面を除く')
bad = 0; worst = 0.0; skipped = 0
for name, s, kw in cases:
    try:
        replay.make_image.opaque_src = kw.get('is_filter', False)
        P.a.run_frame(s, **kw); ia = replay.replay(P.a)
        P.b.run_frame(s, **kw); ib = replay.replay(P.b)
    except replay.TooBig as ex:
        skipped += 1; continue
    except Exception as ex:
        bad += 1; print('## CRASH', name, ex); continue
    if ia.shape != ib.shape:
        bad += 1; print('##', name, 'size', ia.shape, 'vs', ib.shape); continue
    d = np.abs(ia - ib); d[np.isnan(ia) & np.isnan(ib)] = 0
    m = float(np.nanmax(d)) if d.size else 0.0
    if m > 0 or np.isnan(d).any():
        bad += 1; worst = max(worst, m)
        n_px = int((d.max(-1) > 0).sum())
        print('##', name, f'max diff {m:.6g}, {n_px} px differ of {d.shape[0] * d.shape[1]}', json.dumps(s, ensure_ascii=False), kw)
        if png:
            os.makedirs(png, exist_ok=True)
            replay.save_png(os.path.join(png, f'{name}_a.png'), ia); replay.save_png(os.path.join(png, f'{name}_b.png'), ib)
            replay.save_png(os.path.join(png, f'{name}_diff.png'), np.clip(d * 10, 0, 1))
print(f'{bad}/{len(cases) - skipped} cases differ in pixels (worst {worst:.6g}; {skipped} skipped as too big for CPU)')
