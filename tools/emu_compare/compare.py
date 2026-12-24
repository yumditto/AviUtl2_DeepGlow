import os, re, sys, struct, json, math, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu

# 比べる 2 つの .auf2 (環境変数で指定)。ORIG = 基準 (1.4.0 の配布物)、NEW = 作り直した版
ORIG = os.environ.get('LUMINA_ORIG', 'LuminaGlow_v1.4.0.auf2')
NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')

F4 = ['p0', 'p1', 'l0_m', 'l0_c', 'l0_s', 'l1_m', 'l1_c', 'l1_s', 'streak_color', 'tint', 'dirt_m', 'dirt_c', 'dirt_s', 'dirt_p',
      'rays_color', 'pmask_a', 'pmask_b', 'cs_p', 'cs_to0', 'cs_to1', 'cs_to2', 'cs_from0', 'cs_from1', 'cs_from2', 'luma_in', 'luma_w',
      'tw_a', 'tw_b', 'bk0', 'bk1', 'tex_sz'] + [f'ray_m{i}' for i in range(6)] + [f'ray_c{i}' for i in range(6)] + [f'ray_s{i}' for i in range(6)] + \
     ['shine_a', 'shine_b', 'shine_c', 'shine_d', 'shine_color', 'edge_p', 'fuse_a', 'fuse_b', 'fuse_w']
assert 32 + 16 * len(F4) == 960, 32 + 16 * len(F4)

def decode(cbhex):
    b = bytes.fromhex(cbhex)
    if len(b) < 960: b = b + b'\0' * (960 - len(b))
    out = {}
    v = struct.unpack('<8i', b[:32])
    out['src_size'] = v[0:2]; out['dst_size'] = v[2:4]; out['offset'] = v[4:6]; out['flags'] = (v[6],); out['taps'] = (v[7],)
    for i, n in enumerate(F4):
        out[n] = struct.unpack('<4f', b[32 + 16 * i: 48 + 16 * i])
    return out

# 1.4.2 からは定数もビット単位で同じなので、既定は完全一致。丸めの差を許すときは EMU_TOL=1
_TOL = (1e-5, 1e-6) if os.environ.get('EMU_TOL') else (0.0, 0.0)


def close(a, b, rel=_TOL[0], ab=_TOL[1]):
    if isinstance(a, int) or isinstance(b, int): return a == b
    if math.isnan(a) and math.isnan(b): return True
    return abs(a - b) <= ab + rel * max(abs(a), abs(b))

def diff_frames(pa, pb, ea=None, eb=None, max_lines=40):
    lines = []
    if [p['cs'] for p in pa] != [p['cs'] for p in pb]:
        lines.append('passes: ' + ' '.join(p['cs'][3:] for p in pa) + '  VS  ' + ' '.join(p['cs'][3:] for p in pb))
        return lines
    for i, (a, b) in enumerate(zip(pa, pb)):
        tag = f'#{i} {a["cs"]}'
        if a['groups'] != b['groups']: lines.append(f'{tag} groups {a["groups"]} vs {b["groups"]}')
        if a['srv'] != b['srv']: lines.append(f'{tag} srv {a["srv"]} vs {b["srv"]}')
        if a['uav'] != b['uav']: lines.append(f'{tag} uav {a["uav"]} vs {b["uav"]}')
        da, db = decode(a['cb']), decode(b['cb'])
        for k in da:
            if not all(close(x, y) for x, y in zip(da[k], db[k])):
                if k == 'flags':
                    lines.append(f'{tag} flags {da[k][0]:#x} vs {db[k][0]:#x} (xor {da[k][0]^db[k][0]:#x})')
                else:
                    lines.append(f'{tag} {k} {fmt(da[k])} vs {fmt(db[k])}')
        if len(lines) > max_lines: break
    if ea is not None and eb is not None:
        oa = [x for x in ea if x['op'] != 'dispatch']; ob = [x for x in eb if x['op'] != 'dispatch']
        if oa != ob: lines.append(f'events {oa} vs {ob}')
    return lines

def fmt(t):
    return '(' + ', '.join(f'{x:.6g}' if isinstance(x, float) else str(x) for x in t) + ')'

# NEW で足した項目 (カンマ区切り)。比べるときは NEW の初期値のまま (1.5.0: 絞り::羽根の数,絞り::丸み,絞り::回転)
NEW_ITEMS = set(filter(None, os.environ.get('LUMINA_NEW_ITEMS', '').split(',')))


def norm_log(line):
    # 1.5.0 の診断のログは末尾に絞りの計画が付く。絞りを使っていなければ消して比べる
    # 1.7.0 で名前を変えた (ログの頭 [LuminousGlow])。名前は問わずに比べる
    # 1.8.2 で余白が左右・上下別になった。余白の大きさは pixels.py で見るので、ログでは比べない
    if not isinstance(line, str): return line
    line = re.sub(r'余白=.*? → \d+x\d+', '余白', line)
    return line.replace(' | 絞り: 段=-1 FFT=0x0 帯=0', '').replace('[LuminousGlow] ', '[Lumina Glow] ').replace(
        'LuminousGlow for AviUtl2', 'Lumina Glow for AviUtl2')


class Pair:
    def __init__(self):
        self.a = Emu(ORIG); self.a.init()
        self.b = Emu(NEW); self.b.init()
        # 1.4.5 でグローの並びを変えたので、並びは問わず同じ項目があること (NEW で足した項目は除く)
        assert sorted(self.a.items) == sorted(k for k in self.b.items if k not in NEW_ITEMS)
    def run(self, settings, **kw):
        pa = self.a.run_frame(settings, **kw); ea = list(self.a.events); la = [norm_log(x) for x in self.a.log]
        pb = self.b.run_frame(settings, **kw); eb = list(self.b.events); lb = [norm_log(x) for x in self.b.log]
        return pa, pb, ea, eb, la, lb

if __name__ == '__main__':
    P = Pair()
    print('samplers same:', P.a.samplers == P.b.samplers)
    pa, pb, ea, eb, la, lb = P.run({})
    d = diff_frames(pa, pb, ea, eb)
    print('\n'.join(d) if d else 'default: identical')


def streak_smooth(settings, defaults):
    """1.8.1 で筋をなめらかに作る場面か (core の streak_smoothness > 0)。1.8.0 以前と比べるとき、違ってよい場面を分ける"""
    v = lambda k: float(settings.get(k, defaults[k]))
    r = v('半径') * min(max(v('筋::長さ'), 0.0), 20.0)
    if not v('筋::有効') or r <= 0: return False
    ky = 2.0 ** (-1.0 - 6.0 * (1.0 - min(max(v('筋::太さ'), 0.0), 1.0)))
    s0 = (1.0, 1.25, 1.7)[int(v('品質::ぼかし'))]
    return r * ky * 0.5 / s0 < 2.0 ** 1.4
