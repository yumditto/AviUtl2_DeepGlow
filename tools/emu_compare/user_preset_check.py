"""1.6.0 の自作プリセット (今の設定を保存 / カスタム (ファイル) で適用) を疑似環境で確かめる。

本体の .auf2 を疑似 CPU で動かし、ボタンを押す。ファイルは emu_d3d の仮のファイル置き場 (e.vfs) に書かれる。
  1. 保存: プリセット・診断のほかの項目が「設定名=値」で書かれ、種類が「カスタム (ファイル)」・ファイルがそれになる。同じ秒なら _2
  2. 適用: ファイルの値に戻る。ファイルに無い項目は初期値。プリセット・診断は書かない
  3. 無いファイル・違うファイル・ファイル未選択では何も書かない

使い方: LUMINA_NEW=... python3 user_preset_check.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminaGlow.auf2')
bad = 0
def check(cond, what):
    global bad
    print(('OK  ' if cond else 'NG  ') + what)
    bad += 0 if cond else 1

e = Emu(NEW); e.init()
groups = {n: g for t, n, g, a in e._raw_items()}
check(e.select_options('プリセット::種類')[-1] == ('カスタム (ファイル)', 100), '種類の最後が「カスタム (ファイル)」(値 100)')
hv = {'半径': '250.0', 'グロー::種類': '絞り (アイリス)', '絞り::羽根の数': '5', '光条::色': 'ffcc88',
      'レンズダート::画像': 'C:\\a b\\写真\\dirt=1.png', '診断::ログ': '1', 'プリセット::種類': 'ネオン'}
calls, log = e.press('プリセット::今の設定を保存', hv)
folder = e.docs + '\\Lumina Glow\\プリセット'
name = folder + '\\プリセット_2026-12-19_160509.lgpreset'
check(list(e.vfs) == [name], f'保存したファイル: {list(e.vfs)}')
text = e.vfs.get(name, b'').decode('utf-8')
check(text.startswith('\ufeff[Lumina Glow プリセット]\r\n'), '見出し (BOM 付き UTF-8・CRLF)')
body = dict(l.split('=', 1) for l in text.split('\r\n')[2:] if '=' in l)
check(body == {k: v for k, v in hv.items() if groups.get(k) not in ('プリセット', '診断')}, f'中身: {body}')
sets = [c for c in calls if c[0] == 'set']
check(sets == [('set', 'プリセット::ファイル', name), ('set', 'プリセット::種類', 'カスタム (ファイル)')], f'保存のあとに書く値: {sets}')
check(any('今の設定をプリセットに保存した' in l for l in log), 'ログ')
e.press('プリセット::今の設定を保存', hv)
check(name.replace('.lgpreset', '_2.lgpreset') in e.vfs, '同じ秒の 2 つ目は _2')

hv2 = {'半径': '100.0', 'グロー::種類': '指数 (物理的)', '光条::色': 'ffffff', '露出': '3.00', 'プリセット::種類': 'カスタム (ファイル)',
       'プリセット::ファイル': name, '診断::ログ': '1'}
calls, log = e.press('プリセット::適用', hv2)
sets = {c[1]: c[2] for c in calls if c[0] == 'set'}
for k in ('半径', 'グロー::種類', '絞り::羽根の数', '光条::色', 'レンズダート::画像'):
    check(sets.get(k) == hv[k], f'適用: {k} = {sets.get(k)}')
check(sets.get('露出') == '0.00', f'ファイルに無い項目は初期値: 露出 = {sets.get("露出")}')
check(not any(groups.get(k) in ('プリセット', '診断') for k in sets), 'プリセット・診断は書かない')
check(any('カスタムプリセット「プリセット_2026-12-19_160509.lgpreset」を適用した' in l for l in log), f'ログ: {log}')

e.vfs['C:\\x.lgpreset'] = b'\x89PNG\r\n'
for p, word in [('C:\\none.lgpreset', '読めなかった'), ('C:\\x.lgpreset', 'ファイルではない'), ('', '選んでください')]:
    hv2['プリセット::ファイル'] = p
    calls, log = e.press('プリセット::適用', hv2)
    check(not [c for c in calls if c[0] == 'set'] and any(word in l for l in log), f'{p!r}: 何も書かず「{word}」')
print(f'{bad} NG')
sys.exit(1 if bad else 0)
