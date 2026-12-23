"""作業用テクスチャがどれだけ残るかを数える (S17)。疑似 GPU で AddRef / Release を数えて、生きているテクスチャの量を出す。

  python3 -I tools/emu_compare/memory.py drag  path/to/LuminousGlow.auf2   # 半径のスライダーを 100 → 900 → 100 と動かす
  python3 -I tools/emu_compare/memory.py multi path/to/LuminousGlow.auf2   # 大きさの違うオブジェクト 3 つを毎フレーム描く
  python3 -I tools/emu_compare/memory.py blink path/to/LuminousGlow.auf2   # 出現を 100 → 0 → 100 と交互に変える (1.8.2)

1.4.3 まではスライダーを動かすと値ごとのテクスチャが溜まった (drag で 2.3 GB のまま)。
1.4.4 では、戻すと今の大きさの分だけになり (12 MB)、multi では作り直しが起きない (1.4.0 と同じ 34 枚)。
blink でも、光らないコマをはさんで作り直しが起きない
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu

BPP = {10: 8, 2: 16, 28: 4, 87: 4, 24: 4, 11: 8, 41: 4, 16: 8, 54: 2}  # DXGI_FORMAT → バイト/画素
_com = Emu.com


def _counting_com(self, kind, idx):
    if kind == 'tex' and idx in (1, 2):  # AddRef / Release
        o = self.objs.get(self.arg(0), {})
        if 'ref' in o:
            o['ref'] += 1 if idx == 1 else -1
            return max(o['ref'], 0)
        return 1
    if kind == 'device' and idx == 5:  # CreateTexture2D
        r = _com(self, kind, idx)
        o = self.objs[self.r64(self.arg(3))]
        o['ref'] = 1
        o['bytes'] = o['w'] * o['h'] * BPP.get(o['desc'][4], 8)
        self.created = getattr(self, 'created', 0) + 1
        return r
    return _com(self, kind, idx)


Emu.com = _counting_com


def live_mb(e):
    return sum(o['bytes'] for o in e.objs.values() if o.get('ref', 0) > 0) / 2**20


def main():
    mode, path = sys.argv[1], sys.argv[2]
    e = Emu(path)
    e.init()
    if mode == 'drag':
        seq = [100.0] + [float(r) for r in range(150, 901, 50)] + [100.0] * 5
        peak = 0.0
        for i, r in enumerate(seq):
            e.run_frame({'半径': r}, w=600, h=200)
            m = live_mb(e)
            peak = max(peak, m)
            print(f'{i:3d} 半径={r:5.0f} 作業用={m:8.1f} MB 作った数={getattr(e, "created", 0)}')
        print(f'最大 {peak:.1f} MB / 戻した後 {live_mb(e):.1f} MB')
    elif mode == 'multi':
        objs = [(101, 600, 200, 300.0), (102, 300, 100, 500.0), (103, 600, 200, 300.0)]
        for f in range(6):
            for eid, w, h, r in objs:
                e.run_frame({'半径': r}, w=w, h=h, effect_id=eid)
            print(f'フレーム {f}: 作業用={live_mb(e):7.1f} MB 作った数={e.created}')
    elif mode == 'blink':
        for f in range(8):
            e.run_frame({'グロー::出現': 0.0 if f % 2 else 100.0}, w=600, h=200)
            print(f'フレーム {f}: 作業用={live_mb(e):7.1f} MB 作った数={e.created}')
    else:
        sys.exit('mode は drag / multi / blink')


if __name__ == '__main__':
    main()
