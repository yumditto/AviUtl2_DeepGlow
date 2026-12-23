r"""1.6.0 の自作プリセット (今の設定を保存 / カスタム (ファイル) で適用) を疑似環境で確かめる。

本体の .auf2 を疑似 CPU で動かし、ボタンを押す。ファイルは emu_d3d の仮のファイル置き場 (e.vfs) に書かれる。
  1. 保存 (1.6.1): ボタンでは値を読むだけで、呼び出しのあと (タイマー) に「名前を付けて保存」の窓を出し、選んだ場所に
     プリセット・診断のほかの項目を「設定名=値」で書く。初めはドキュメント\LuminousGlow\プリセット、次からは前のフォルダ。キャンセルでは何も書かない
  2. 適用: ファイルの値に戻る。ファイルに無い項目は初期値。プリセット・診断は書かない
  3. 無いファイル・違うファイル・ファイル未選択では何も書かない
  4. 動きを付けた値 (「10.0,250.0,直線移動,0」) もそのまま戻る。本体が受け付けなければ始まりの値 (1.8.2)
  5. 書く途中で失敗しても前のファイルが残る。終了のとき、待っている保存の窓を取り消す (1.8.2)

使い方: LUMINA_NEW=... python3 user_preset_check.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_d3d import Emu

NEW = os.environ.get('LUMINA_NEW', 'build-mingw/plugin/LuminousGlow.auf2')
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
folder = e.docs + '\\LuminousGlow\\プリセット'
name = 'D:\\私のプリセット\\きらきら.lgpreset'
e.vdirs.add('D:\\私のプリセット')
e.save_choice = name
calls, log = e.press('プリセット::設定を保存', hv)
check(not e.vfs and not e.save_dialogs and len(e.timers) == 1, 'ボタンの中では窓を出さず、値を読むだけ (本体の編集の最中を避ける)')
check(not [c for c in calls if c[0] == 'set'], 'ボタンの中では何も書かない')
e.log = []
e.fire_timers()
dlg = e.save_dialogs[-1] if e.save_dialogs else {}
check(dlg.get('dir') == folder and dlg.get('name') == 'プリセット_2026-12-19_160509.lgpreset', f'窓の初めの場所・名前: {dlg.get("dir")} / {dlg.get("name")}')
check(dlg.get('owner') == 0x4242 and dlg.get('defext') == 'lgpreset' and dlg.get('flags', 0) & 0x2, '窓の持ち主・拡張子・上書きの確認 (OFN_OVERWRITEPROMPT)')
check(list(e.vfs) == [name], f'選んだ場所に保存: {list(e.vfs)}')
text = e.vfs.get(name, b'').decode('utf-8')
check(text.startswith('\ufeff[LuminousGlow プリセット]\r\n'), '見出し (BOM 付き UTF-8・CRLF)')
body = dict(l.split('=', 1) for l in text.split('\r\n')[2:] if '=' in l)
check(body == {k: v for k, v in hv.items() if groups.get(k) not in ('プリセット', '診断')}, f'中身: {body}')
check(any('設定をプリセットに保存した' in l and name in l for l in e.log), f'ログ: {e.log}')
hv_first, text_first = dict(hv), text
# 2 回目: 前に保存したフォルダから。同じ名前を選ぶと上書き (確認は窓がする)
hv['半径'] = '300.0'
e.press('プリセット::設定を保存', hv); e.fire_timers()
check(e.save_dialogs[-1]['dir'] == 'D:\\私のプリセット', f'2 回目は前のフォルダから: {e.save_dialogs[-1]["dir"]}')
check('半径=300.0' in e.vfs[name].decode('utf-8') and len(e.vfs) == 1, '同じ名前は上書き')
# キャンセル: 何も書かず、エラーも出さない
e.save_choice = None; e.log = []
e.press('プリセット::設定を保存', hv); e.fire_timers()
check(len(e.vfs) == 1 and not any(l.startswith('3:') for l in e.log), 'キャンセルでは何も書かない')
# 2 回押してから窓: 窓は 1 回 (後の値)
e.save_choice = 'D:\\私のプリセット\\b.lgpreset'; n0 = len(e.save_dialogs)
hv['半径'] = '1.0'; e.press('プリセット::設定を保存', hv)
hv['半径'] = '2.0'; e.press('プリセット::設定を保存', hv)
e.fire_timers()
check(len(e.save_dialogs) == n0 + 1 and '半径=2.0' in e.vfs.get(e.save_choice, b'').decode('utf-8'), '続けて押しても窓は 1 回、後の値')

# 適用: 1 回目に保存した中身に戻して読む
e.vfs[name] = text_first.encode('utf-8'); hv = hv_first
hv2 = {'半径': '100.0', 'グロー::種類': '指数 (物理的)', '光条::色': 'ffffff', '露出': '3.00', 'プリセット::種類': 'カスタム (ファイル)',
       'プリセット::ファイル': name, '診断::ログ': '1'}
calls, log = e.press('プリセット::適用', hv2)
sets = {c[1]: c[2] for c in calls if c[0] == 'set'}
for k in ('半径', 'グロー::種類', '絞り::羽根の数', '光条::色', 'レンズダート::画像'):
    check(sets.get(k) == hv[k], f'適用: {k} = {sets.get(k)}')
check(sets.get('露出') == '0.00', f'ファイルに無い項目は初期値: 露出 = {sets.get("露出")}')
check(not any(groups.get(k) in ('プリセット', '診断') for k in sets), 'プリセット・診断は書かない')
check(any('カスタムプリセット「きらきら.lgpreset」を適用した' in l for l in log), f'ログ: {log}')

e.vfs['C:\\x.lgpreset'] = b'\x89PNG\r\n'
for p, word in [('C:\\none.lgpreset', '読めなかった'), ('C:\\x.lgpreset', 'ファイルではない'), ('', '選んでください')]:
    hv2['プリセット::ファイル'] = p
    calls, log = e.press('プリセット::適用', hv2)
    check(not [c for c in calls if c[0] == 'set'] and any(word in l for l in log), f'{p!r}: 何も書かず「{word}」')

# 動きを付けた値 (1.8.2)
moving = {'半径': '10.0,250.0,直線移動,0', 'グロー::出現': '0.0,100.0,補間移動,3|0.5', '露出': '1.50', '角度': '-45.00,90.00,回転,0'}
e.save_choice = 'D:\\私のプリセット\\動き.lgpreset'
e.press('プリセット::設定を保存', moving); e.fire_timers()
now = {'半径': '33.0', '露出': '0.00', 'グロー::出現': '1.0,2.0,直線移動,0', '角度': '0.00', 'プリセット::種類': 'カスタム (ファイル)', 'プリセット::ファイル': e.save_choice}
calls, log = e.press('プリセット::適用', now)
sets = {c[1]: c[2] for c in calls if c[0] == 'set'}
check(all(sets.get(k) == v for k, v in moving.items()), f'動きを付けた値: {[sets.get(k) for k in moving]}')
e.refuse_moving = True
calls, log = e.press('プリセット::適用', now)
last = {c[1]: c[2] for c in calls if c[0] == 'set'}
check([float(last[k]) for k in moving] == [10, 0, 1.5, -45] and not any('書けなかった' in l for l in log), f'動きを受け付けない本体では始まりの値: {[last.get(k) for k in moving]}')
e.refuse_moving = False

# 書く途中の失敗 (1.8.2)
old = dict(e.vfs); e.log = []
e.write_fails = True
e.press('プリセット::設定を保存', {'半径': '77.0'}); e.fire_timers()
e.write_fails = False
check(e.vfs == old and any('書けなかった' in l for l in e.log), f'書けないとき、前のファイルが残る。ログ: {e.log[-1:]}')
e.move_fails = True
e.press('プリセット::設定を保存', {'半径': '78.0'}); e.fire_timers()
e.move_fails = False
check('半径=78.0' in e.vfs[e.save_choice].decode('utf-8') and set(e.vfs) == set(old), '名前を置き換えられない所では、直接書く')

# 終了: 待っている保存の窓を取り消す (1.8.2)。DLL が外れたあとにタイマーが呼ばれると本体が落ちる
e.press('プリセット::設定を保存', {'半径': '79.0'})
check(len(e.timers) == 1, '保存の窓を待っている')
e.call(e.exports['UninitializePlugin'])
check(not e.timers, '終了のとき、待っている保存の窓を取り消す')
print(f'{bad} NG')
sys.exit(1 if bad else 0)
