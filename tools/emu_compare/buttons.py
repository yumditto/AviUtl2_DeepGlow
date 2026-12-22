import os, sys, random, json; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from compare import *
P = Pair(); A = P.a
P.a.alias_text = P.b.alias_text = '[Object]\r\nlayer=1\r\n\r\n[Object.1]\r\neffect.name=Lumina Glow\r\n半径=100.0'
# 1.4.5 でグループの並びとプリセットの名前を変えた。そのときは、書く順番は問わず (同じ値を書けばよい)、
# プリセットの名前は値 (0〜10) で対応させて比べる
SAME_ORDER = [n for t, n, g, it in P.a._raw_items()] == [n for t, n, g, it in P.b._raw_items()]
_oa = dict((v, n) for n, v in P.a.select_options('プリセット::種類')) if 'プリセット::種類' in P.a.items else {}
_ob = dict((v, n) for n, v in P.b.select_options('プリセット::種類')) if 'プリセット::種類' in P.b.items else {}
A2B = {_oa[v]: _ob[v] for v in _oa if v in _ob and _oa[v] != _ob[v]}
B2A = {b: a for a, b in A2B.items()}
def _norm_log(lines):
    out = []
    for l in lines:
        s = str(l)
        for b, a in B2A.items(): s = s.replace('「' + b + '」', '「' + a + '」')
        if '書けなかった: ' in s:
            head, tail = s.split('書けなかった: ', 1)
            s = head + '書けなかった: ' + ' / '.join(sorted(tail.split(' / ')))
        out.append(s)
    return out
def _drop_new(calls, log):
    # NEW で足した項目 (LUMINA_NEW_ITEMS) の読み書きは除き、ログの「N 項目」もその分を引いて比べる (1.5.0)
    if not NEW_ITEMS: return calls, log
    import re
    n_new = len({c[1] for c in calls if c[0] == 'set' and c[1] in NEW_ITEMS})
    kept = [c for c in calls if c[1] not in NEW_ITEMS]
    fix = lambda l: re.sub(r'(\(|: )(\d+) 項目', lambda m: f'{m.group(1)}{int(m.group(2)) - n_new} 項目', str(l), count=1)
    return kept, [fix(l) for l in log]
def press2(n, hv):
    hb = dict(hv)
    if hb.get('プリセット::種類') in A2B: hb['プリセット::種類'] = A2B[hb['プリセット::種類']]
    ca, la = P.a.press(n, hv); cb, lb = P.b.press(n, hb)
    la, lb = ([norm_log(str(l)) for l in x] for x in (la, lb))  # 1.7.0 の名前の変更 (ログの頭) は問わない
    cb, lb = _drop_new(cb, lb)
    if not SAME_ORDER:
        ca, cb = sorted(ca, key=repr), sorted(cb, key=repr)
    la, lb = (la, lb) if SAME_ORDER and not B2A else (_norm_log(la), _norm_log(lb))
    return ca, la, cb, lb
def dec(step):
    s = ('%.6f' % step).rstrip('0')
    return len(s.split('.')[1]) if '.' in s else 0
def host_values(variant, rng, preset=None, randomize=False):
    hv = {}
    for t, n, g, it in A._raw_items():
        if t in ('group', 'hiderule', 'button'): continue
        key = n if n in A.items else f'{g}/{n}'
        v = A.defaults.get(key) if key in A.defaults else A.get_item(key)
        if t == 'track2':
            lo, hi, st = A.track_range(key)
            if randomize and rng.random() < 0.7: v = round(rng.uniform(lo, hi) / st) * st
            hv[n] = ('%.' + str(dec(st)) + 'f') % v if variant == 0 else ('%g' % v)
        elif t == 'check':
            if randomize and rng.random() < 0.7: v = rng.choice([0, 1])
            hv[n] = str(int(v))
        elif t == 'select':
            opts = A.select_options(key)
            if randomize and rng.random() < 0.7: v = rng.choice(opts)[1]
            if n == 'プリセット::種類' and preset is not None: v = preset
            hv[n] = str(v) if variant == 0 else [o for o, x in opts if x == v][0]
        elif t == 'color2':
            if randomize and rng.random() < 0.7: v = rng.randint(0, 0xffffff)
            hv[n] = ('%06x' % v) if variant == 0 else ('%06X' % v)
        elif t == 'file':
            hv[n] = v or ''
    return hv
rng = random.Random(5)
buttons = [(n, g) for t, n, g, it in A._raw_items() if t == 'button']
bad = 0; total = 0
for variant in (0, 1):
    for rnd in (False, True, True):
        for preset in range(11):
            hv = host_values(variant, rng, preset=preset, randomize=rnd)
            ca, la, cb, lb = press2('プリセット::適用', hv)
            total += 1
            if ca != cb or la != lb:
                bad += 1
                sa = [c for c in ca if c[0] == 'set']; sb = [c for c in cb if c[0] == 'set']
                if la != lb: print('  logs', la[:2], lb[:2])
                print('## preset', variant, rnd, preset); print('  A', sa[:40]); print('  B', sb[:40])
        for n, g in buttons:
            if n in ('プリセット::適用',): continue
            hv = host_values(variant, rng, randomize=rnd)
            ca, la, cb, lb = press2(n, hv)
            total += 1
            if ca != cb or la != lb:
                bad += 1
                sa = [c for c in ca if c[0] == 'set']; sb = [c for c in cb if c[0] == 'set']
                if la != lb: print('  logs', la[:2], lb[:2])
                print('## button', variant, rnd, n); print('  A', sa[:40]); print('  B', sb[:40])

# いろいろな書き方・書けない項目を混ぜる
TRK = lambda v, st: rng.choice([('%.' + str(dec(st)) + 'f') % v, '%g' % v, '%.1f' % v, '%.4f' % v, str(int(v)), ' %g' % v, '', None])
for n_case in range(400):
    hv = host_values(rng.choice([0, 1]), rng, preset=rng.randint(0, 10) if rng.random() < 0.9 else None, randomize=True)
    if rng.random() < 0.15: hv['プリセット::種類'] = rng.choice(['-1', '11', ' 2', '2.0', 'abc', '', 'シネマ', '+3'])
    for t, n, g, it in A._raw_items():
        if n not in hv or rng.random() < 0.6: continue
        key = n if n in A.items else f'{g}/{n}'
        if t == 'track2':
            lo, hi, st = A.track_range(key); v = round(rng.uniform(lo, hi) / st) * st
            x = TRK(v, st)
            if x is None: hv.pop(n)
            else: hv[n] = x
        elif t == 'color2':
            hv[n] = rng.choice(['#ffffff', '0xFFFFFF', 'FFFFFF80', 'abcdef12', 'ff9a3c', '16751164', 'Ab12Cd', ''])
        elif t == 'check':
            hv[n] = rng.choice(['0', '1', 'true', 'false', '', '0.0'])
        elif t == 'select':
            hv[n] = rng.choice(['0', '1', '-1', '+1', '00', ' 1', 'なし', 'foo', ''])
        elif t == 'file':
            hv[n] = rng.choice(['', 'C:\\x.png'])
    fails = set(rng.sample(sorted(hv), rng.randint(0, 4))) if rng.random() < 0.5 else set()
    btn = rng.choice([n for n, g in buttons])
    P.a.fail_keys = fails; P.b.fail_keys = fails
    if rng.random() < 0.2:
        iv = rng.randint(0, 10); P.a.set_item('プリセット::種類', iv); P.b.set_item('プリセット::種類', iv)
    ca, la, cb, lb = press2(btn, hv)
    P.a.fail_keys = set(); P.b.fail_keys = set()
    total += 1
    if ca != cb or la != lb:
        bad += 1
        print('## mixed', n_case, btn, repr(hv.get('プリセット::種類')), P.a.get_item('プリセット::種類'), 'fails', fails)
        for x, y in zip(ca, cb):
            if x != y: print('  first diff', x, y); break
        else: print('  len', len(ca), len(cb))
        if la != lb: print('  log A', la[:2]); print('  log B', lb[:2])
print(f'{bad}/{total} differ')
