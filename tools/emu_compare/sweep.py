import os, sys, json, random, traceback; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from compare import *
P = Pair()
A = P.a
ALL_ON = {'筋::有効': 1, '筋::強さ': 1.0, '光条::有効': 1, '光条::強さ': 1.0, '光芒::有効': 1, '光芒::強さ': 1.0,
          'レンズダート::種類': 1, 'ちらつき::種類': 1, '位置マスク::形': 2, '筋::瞬き': 50.0, '光条::瞬き': 50.0,
          'レンズダート::瞬き': 50.0, '色収差': 1, 'ティント': 4}
# 診断のログ・GPU 時間計測も混ぜるときは SWEEP_ALL=1
SKIP = {'プリセット::種類'} if os.environ.get('SWEEP_ALL') else {'プリセット::種類', '診断::ログ', 'GPU時間計測'}
def values(k):
    t, it = A.items[k]
    if t == 'select': return [v for n, v in A.select_options(k)]
    if t == 'check': return [0, 1]
    if t == 'color2': return [0x000000, 0xff0000, 0x123456, 0xffffff]
    if t == 'track2':
        lo, hi, st = A.track_range(k); d = A.defaults[k]
        vs = {lo, hi, round(lo + (hi - lo) * 0.37 / st) * st, round((lo + (hi - lo) * 0.81) / st) * st}
        for f in (0.5, 1.5, 0.9):
            v = d * f
            if lo <= v <= hi: vs.add(round(v / st) * st)
        return sorted(vs)
    return []
def run_case(name, settings, **kw):
    try:
        pa, pb, ea, eb, la, lb = P.run(settings, **kw)
    except Exception as ex:
        return [f'CRASH {ex}']
    d = diff_frames(pa, pb, ea, eb, max_lines=6)
    if P.a.host_calls != P.b.host_calls: d.append(f'host calls {P.a.host_calls} vs {P.b.host_calls}')
    if la != lb: d.append(f'logs {la[:3]} vs {lb[:3]}')
    return d
cases = []
mode = sys.argv[1] if len(sys.argv) > 1 else 'items'
if mode == 'items':
    for ctx_name, ctx in (('default', {}), ('all_on', ALL_ON)):
        for k in A.items:
            if k in SKIP or A.items[k][0] not in ('select', 'check', 'color2', 'track2'): continue
            for v in values(k):
                s = dict(ctx); s[k] = v
                cases.append((f'{ctx_name} {k}={v}', s, {}))
elif mode == 'sizes':
    for ctx_name, ctx in (('default', {}), ('all_on', ALL_ON)):
        for (w, h) in ((1, 1), (2, 3), (17, 33), (999, 3), (1920, 1080), (3840, 2160), (4097, 15), (640, 361)):
            for filt in (False, True):
                for r in (0.5, 100, 3000):
                    s = dict(ctx); s['半径'] = r
                    cases.append((f'{ctx_name} {w}x{h} filter={filt} r={r}', s, {'w': w, 'h': h, 'is_filter': filt}))
elif mode == 'host':
    layers = {1: (300, 200), 2: (640, 360), 4: (123, 457), 5: (1920, 1080)}
    P.a.host_layers = layers; P.b.host_layers = layers
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    paths = ['', 'C:\\img\\dirt.png', 'D:\\素材\\光.png', 'x.jpg']
    keys = [k for k in A.items if k not in SKIP and A.items[k][0] in ('select', 'check', 'color2', 'track2')]
    for n in range(int(sys.argv[3]) if len(sys.argv) > 3 else 300):
        s = dict(ALL_ON) if rng.random() < 0.4 else {}
        s['入力::マスク'] = rng.choice([0, 1, 2]); s['マスクのレイヤーの指定'] = rng.choice([0, 1])
        s['マスクのレイヤー'] = float(rng.choice([-3, -2, -1, 0, 1, 2, 3, 5, 6]))
        s['マスクの位置'] = rng.choice([0, 1]); s['マスクを反転'] = rng.choice([0, 1])
        s['光の元'] = rng.choice([0, -1, 1, 2]); s['光の元::画像'] = rng.choice(paths)
        s['光の元::レイヤーの指定'] = rng.choice([0, 1]); s['光の元::レイヤー'] = float(rng.choice([-3, -2, -1, 0, 1, 2, 3, 5, 6]))
        s['光の元::位置'] = rng.choice([0, 1, 2]); s['光の元::拡大率'] = rng.choice([1.0, 50.0, 100.0, 333.3])
        s['光の元::混ぜ方'] = rng.choice([1, 2, 3])
        s['レンズダート::種類'] = rng.choice([0, 1, 2, 2]); s['レンズダート::画像'] = rng.choice(paths)
        s['レンズダート::拡大率'] = rng.choice([10.0, 100.0, 250.0])
        for k in rng.sample(keys, rng.randint(0, 10)):
            if k not in s: s[k] = rng.choice(values(k))
        w = rng.choice([64, 640, 1280, 333]); h = rng.choice([64, 360, 720, 77])
        cases.append((f'host{n}', s, {'w': w, 'h': h, 'is_filter': rng.random() < 0.3, 'time': rng.uniform(0, 30), 'index': rng.randint(0, 5)}))
elif mode == 'random':
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    keys = [k for k in A.items if k not in SKIP and A.items[k][0] in ('select', 'check', 'color2', 'track2')]
    for n in range(int(sys.argv[3]) if len(sys.argv) > 3 else 200):
        s = dict(ALL_ON) if rng.random() < 0.6 else {}
        for k in rng.sample(keys, rng.randint(3, 25)):
            s[k] = rng.choice(values(k))
        w = rng.choice([64, 640, 1280, 1920, 333, 1001]); h = rng.choice([64, 360, 720, 1080, 77, 501])
        cases.append((f'rand{n}', s, {'w': w, 'h': h, 'is_filter': rng.random() < 0.3, 'time': rng.uniform(0, 30), 'index': rng.randint(0, 5)}))
# 1.8.1 で筋をなめらかに作る場面は違ってよい (SMOOTH_STREAK=1 のとき)。数だけ分けて数える
SPLIT = bool(os.environ.get('SMOOTH_STREAK'))
bad = 0; smooth = smooth_diff = 0
for name, s, kw in cases:
    d = run_case(name, s, **kw)
    if SPLIT and streak_smooth(s, A.defaults):
        smooth += 1; smooth_diff += bool(d) and not d[0].startswith('CRASH')
        if not (d and d[0].startswith('CRASH')): continue
    if d:
        bad += 1
        print('##', name, json.dumps(s, ensure_ascii=False) if mode in ('random', 'host') else '', kw if kw else '')
        for l in d[:6]: print('   ', l[:300])
print(f'{bad}/{len(cases) - smooth} cases differ' + (f' (ほかに筋をなめらかに作る場面 {smooth}、うち違うもの {smooth_diff})' if SPLIT else ''))
