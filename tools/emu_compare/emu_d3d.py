# AviUtl2 フィルタプラグイン (.auf2, MinGW x64) を unicorn で動かし、偽の D3D11 で
# 「どのシェーダを・どの画像に・どの定数で実行したか」を記録する。
import struct, sys, json, math, zlib
import pefile
from unicorn import *
from unicorn.x86_const import *
import keystone

STUB = 0x10000000; STUB_SIZE = 0x200000
HEAP = 0x20000000; HEAP_SIZE = 0x10000000
STK = 0x40000000; STK_SIZE = 0x200000
DATA = 0x50000000; DATA_SIZE = 0x200000

ks = keystone.Ks(keystone.KS_ARCH_X86, keystone.KS_MODE_64)

class Emu:
    def __init__(self, path):
        self.pe = pe = pefile.PE(path)
        self.base = base = pe.OPTIONAL_HEADER.ImageBase
        img = pe.get_memory_mapped_image()
        size = (len(img) + 0xfff) & ~0xfff
        self.mu = mu = Uc(UC_ARCH_X86, UC_MODE_64)
        mu.mem_map(base, size); mu.mem_write(base, bytes(img))
        for a, s in ((STUB, STUB_SIZE), (HEAP, HEAP_SIZE), (STK, STK_SIZE), (DATA, DATA_SIZE)):
            mu.mem_map(a, s)
        self.heap = HEAP
        self.data = DATA
        # TEB (gs:[0x30] = 自分自身, +8/+0x10 = スタック範囲)
        teb = DATA
        mu.mem_write(teb + 0x30, struct.pack('<Q', teb))
        mu.mem_write(teb + 0x08, struct.pack('<Q', STK + STK_SIZE))
        mu.mem_write(teb + 0x10, struct.pack('<Q', STK))
        mu.mem_write(teb + 0x60, struct.pack('<Q', teb + 0x1000))  # PEB
        mu.reg_write(UC_X86_REG_GS_BASE, teb)
        self.handlers = {}
        self.stub_next = STUB + 0x1000
        self.log = []
        self.tls = {}
        self.objs = {}      # addr -> dict
        self.passes = []
        self.events = []
        self.samplers = []
        mu.hook_add(UC_HOOK_CODE, self._hook, begin=STUB, end=STUB + STUB_SIZE)
        self.RET = STUB
        mu.mem_write(self.RET, b'\xf4')
        # _initterm を emulated コードで (関数ポインタの列を順に呼ぶ)
        code, _ = ks.asm("""
            push rbx; push rsi; sub rsp, 0x28; mov rbx, rcx; mov rsi, rdx
            L1: cmp rbx, rsi; jae L3; mov rax, [rbx]; test rax, rax; je L2; call rax
            L2: add rbx, 8; jmp L1
            L3: add rsp, 0x28; pop rsi; pop rbx; xor eax, eax; ret""", 0x10000100)
        mu.mem_write(0x10000100, bytes(code))
        self._imports()

    # ---- memory helpers
    def alloc(self, n, align=16):
        self.heap = (self.heap + align - 1) & ~(align - 1)
        a = self.heap; self.heap += max(n, 1) + 16
        self.mu.mem_write(a, b'\0' * max(n, 1))
        return a
    def r8(self, a): return self.mu.mem_read(a, 1)[0]
    def r32(self, a): return struct.unpack('<I', self.mu.mem_read(a, 4))[0]
    def ri32(self, a): return struct.unpack('<i', self.mu.mem_read(a, 4))[0]
    def r64(self, a): return struct.unpack('<Q', self.mu.mem_read(a, 8))[0]
    def w32(self, a, v): self.mu.mem_write(a, struct.pack('<I', v & 0xffffffff))
    def w64(self, a, v): self.mu.mem_write(a, struct.pack('<Q', v & 0xffffffffffffffff))
    def wd(self, a, v): self.mu.mem_write(a, struct.pack('<d', v))
    def rd(self, a): return struct.unpack('<d', self.mu.mem_read(a, 8))[0]
    def cstr(self, a, n=4096):
        out = bytearray()
        while a and len(out) < n:
            b = self.r8(a)
            if b == 0: break
            out.append(b); a += 1
        return bytes(out)
    def wstr(self, a, n=4096):
        out = []
        while a and len(out) < n:
            c = struct.unpack('<H', self.mu.mem_read(a, 2))[0]
            if c == 0: break
            out.append(chr(c)); a += 2
        return ''.join(out)
    def new_wstr(self, s):
        b = s.encode('utf-16-le') + b'\0\0'
        a = self.alloc(len(b)); self.mu.mem_write(a, b); return a
    def new_cstr(self, s):
        b = s.encode('utf-8') + b'\0'
        a = self.alloc(len(b)); self.mu.mem_write(a, b); return a
    def reg(self, r): return self.mu.reg_read(r)
    def arg(self, i):
        if i < 4: return self.reg([UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9][i])
        return self.r64(self.reg(UC_X86_REG_RSP) + 0x28 + 8 * (i - 4))
    def farg(self, i):
        x = self.mu.reg_read([UC_X86_REG_XMM0, UC_X86_REG_XMM1, UC_X86_REG_XMM2, UC_X86_REG_XMM3][i])
        return struct.unpack('<d', struct.pack('<Q', x & 0xffffffffffffffff))[0]
    def fret(self, v):
        self.mu.reg_write(UC_X86_REG_XMM0, struct.unpack('<Q', struct.pack('<d', v))[0])

    def stub(self, name, fn):
        a = self.stub_next; self.stub_next += 16
        self.mu.mem_write(a, b'\xc3')
        self.handlers[a] = (name, fn)
        return a

    def _hook(self, uc, addr, size, ud):
        h = self.handlers.get(addr)
        if h is None: return
        name, fn = h
        r = fn() if fn else 0
        if r is None: r = 0
        uc.reg_write(UC_X86_REG_RAX, r & 0xffffffffffffffff)

    def call(self, addr, *args, fargs=None):
        sp = STK + STK_SIZE - 0x1000
        extra = list(args[4:])
        sp -= 8 * len(extra) + 0x28
        sp &= ~0xf
        sp -= 8  # return address
        self.w64(sp, self.RET)
        for i, v in enumerate(extra): self.w64(sp + 0x28 + 8 * i, v)
        regs = [UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9]
        for i, v in enumerate(args[:4]): self.mu.reg_write(regs[i], v & 0xffffffffffffffff)
        self.mu.reg_write(UC_X86_REG_RSP, sp)
        self.mu.emu_start(addr, self.RET, count=2_000_000_000)
        return self.reg(UC_X86_REG_RAX)

    def nested_call(self, addr, *args, thread=None):
        """関数の置き換え (stub) の中から、もう 1 度プラグインの関数を呼ぶ (本体が、画像を写している最中に描画を呼ぶ場面。1.9.0)。
        thread を付けると、その間だけ別のスレッドのふりをする"""
        saved = self.mu.context_save()
        sp = (self.reg(UC_X86_REG_RSP) - 0x4000) & ~0xf
        extra = list(args[4:])
        sp -= (8 * len(extra) + 0x2f) & ~0xf
        sp -= 8
        self.w64(sp, self.RET)
        for i, v in enumerate(extra): self.w64(sp + 0x28 + 8 * i, v)
        for r, v in zip([UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9], args[:4]):
            self.mu.reg_write(r, v & 0xffffffffffffffff)
        self.mu.reg_write(UC_X86_REG_RSP, sp)
        old = getattr(self, 'thread_id', None)
        if thread is not None: self.thread_id = thread
        self.mu.emu_start(addr, self.RET, count=2_000_000_000)
        self.thread_id = old
        r = self.reg(UC_X86_REG_RAX)
        self.mu.context_restore(saved)
        return r

    # ---- imports
    def _imports(self):
        e = self
        def malloc(): return e.alloc(e.arg(0))
        def calloc(): return e.alloc(e.arg(0) * e.arg(1))
        def realloc():
            p, n = e.arg(0), e.arg(1)
            q = e.alloc(n)
            if p:
                old = e.sizes.get(p, n)
                e.mu.mem_write(q, bytes(e.mu.mem_read(p, min(old, n))))
            e.sizes[q] = n
            return q
        e.sizes = {}
        def malloc_track():
            n = e.arg(0); p = e.alloc(n); e.sizes[p] = n; return p
        def memcpy():
            d, s, n = e.arg(0), e.arg(1), e.arg(2)
            if n: e.mu.mem_write(d, bytes(e.mu.mem_read(s, n)))
            return d
        def memset():
            d, c, n = e.arg(0), e.arg(1) & 0xff, e.arg(2)
            if n: e.mu.mem_write(d, bytes([c]) * n)
            return d
        def memcmp():
            a, b, n = e.arg(0), e.arg(1), e.arg(2)
            x, y = bytes(e.mu.mem_read(a, n)), bytes(e.mu.mem_read(b, n))
            return 0 if x == y else (-1 if x < y else 1)
        def memchr():
            a, c, n = e.arg(0), e.arg(1) & 0xff, e.arg(2)
            buf = bytes(e.mu.mem_read(a, n)); i = buf.find(bytes([c]))
            return 0 if i < 0 else a + i
        def strlen(): return len(e.cstr(e.arg(0), 1 << 20))
        def wcslen(): return len(e.wstr(e.arg(0), 1 << 20))
        def strcmp():
            a, b = e.cstr(e.arg(0)), e.cstr(e.arg(1)); return 0 if a == b else (-1 if a < b else 1)
        def strncmp():
            n = e.arg(2); a, b = e.cstr(e.arg(0))[:n], e.cstr(e.arg(1))[:n]; return 0 if a == b else (-1 if a < b else 1)
        def wcscmp():
            a, b = e.wstr(e.arg(0)), e.wstr(e.arg(1)); return 0 if a == b else ((-1 & 0xffffffff) if a < b else 1)
        def strchr():
            a, c = e.arg(0), e.arg(1) & 0xff; s = e.cstr(a); i = s.find(bytes([c]))
            if c == 0: return a + len(s)
            return 0 if i < 0 else a + i
        def hypot(): e.fret(math.hypot(e.farg(0), e.farg(1)))
        def tan(): e.fret(math.tan(e.farg(0)))  # 1.8.0 で足した (無いあいだは引数がそのまま返り、絞りの多角形の大きさがずれていた)
        def log10(): e.fret(math.log10(e.farg(0)) if e.farg(0) > 0 else -math.inf)
        def atoi():
            try: return int(e.cstr(e.arg(0)).strip() or b'0')
            except: return 0
        def strtoul():
            s = e.cstr(e.arg(0)).decode('latin1'); base = e.arg(2)
            try: v = int(s.strip(), base or 0)
            except: v = 0
            if e.arg(1): e.w64(e.arg(1), e.arg(0) + len(s))
            return v
        def isalpha(): return 1 if chr(e.arg(0) & 0xff).isalpha() else 0
        def isspace(): return 1 if chr(e.arg(0) & 0xff) in ' \t\n\r\v\f' else 0
        e.errno = e.alloc(16); e.iob = e.alloc(0x100); e.lconv = e.alloc(0x100)
        e.mu.mem_write(e.lconv, struct.pack('<Q', e.new_cstr('.')) + struct.pack('<Q', e.new_cstr('')) + struct.pack('<Q', e.new_cstr('')))
        def stop(): raise RuntimeError('abort/exit called')
        def tls_alloc():
            i = len(e.tls); e.tls[i] = 0; return i
        def tls_get(): return e.tls.get(e.arg(0), 0)
        def tls_set(): e.tls[e.arg(0)] = e.arg(1); return 1
        e.handle_next = 0x100
        def new_handle():
            e.handle_next += 4; return e.handle_next
        def mb2wc():
            cp, flags, src, n, dst, dn = e.arg(0), e.arg(1), e.arg(2), e.ri32_(e.arg(3)), e.arg(4), e.ri32_(e.arg(5))
            s = e.cstr(src) if n == -1 else bytes(e.mu.mem_read(src, n))
            t = s.decode('utf-8', 'replace') + ('\0' if n == -1 else '')
            b = t.encode('utf-16-le')
            if dn == 0: return len(b) // 2
            e.mu.mem_write(dst, b[:dn * 2]); return min(len(b) // 2, dn)
        def wc2mb():
            cp, flags, src, n, dst, dn = e.arg(0), e.arg(1), e.arg(2), e.ri32_(e.arg(3)), e.arg(4), e.ri32_(e.arg(5))
            s = e.wstr(src) + '\0' if n == -1 else bytes(e.mu.mem_read(src, n * 2)).decode('utf-16-le')
            b = s.encode('utf-8')
            if dn == 0: return len(b)
            e.mu.mem_write(dst, b[:dn]); return min(len(b), dn)
        def vquery():
            a, buf = e.arg(0), e.arg(1)
            e.w64(buf, a & ~0xfff); e.w64(buf + 8, e.base); e.w32(buf + 16, 0x40)
            e.w64(buf + 24, 0x1000); e.w32(buf + 32, 0x1000); e.w32(buf + 36, 0x40); e.w32(buf + 40, 0x1000000)
            return 48
        def vprotect():
            if e.arg(3): e.w32(e.arg(3), 0x40)
            return 1
        def d3dcompile():
            entry = e.cstr(e.arg(5)).decode()
            src = bytes(e.mu.mem_read(e.arg(0), e.arg(1)))  # replay.py で同じシェーダの文を使う
            if b'cs_prefilter' in src: e.hlsl = src  # glow.hlsl (1.5.0 から iris.hlsl もある)
            if not hasattr(e, 'entry_src'): e.entry_src = {}
            e.entry_src[entry] = src
            ppcode = e.arg(9)
            blob = e.new_obj('blob', {'entry': entry, 'buf': e.new_cstr('CS:' + entry), 'size': len(entry) + 4})
            e.w64(ppcode, blob)
            if e.arg(10): e.w64(e.arg(10), 0)
            return 0
        # 1.6.0 自作プリセット: ファイルは e.vfs (path → bytes) に置く。フォルダは e.vdirs
        e.vfs = {}; e.vdirs = set(); e.vfiles_open = {}
        e.map_content = None; e.map_reads = []; e.image_sizes = {}  # 1.8.0: 本体の画像を CPU に読むときの中身
        e.gpu_read = None      # 1.9.0: シェーダが書いた画像を CPU に読むとき、中身を作る関数 (replay.attach)
        e.layer_effects = True  # 1.9.0: 「layer:番号+」(レイヤーの効果も反映) を使えるか
        e.on_copy = None       # 1.9.0: 画像を写す呼び出しの中で呼ぶ関数 (dst, src)
        e.docs = 'C:\\Users\\emu\\Documents'
        INVALID = 0xffffffffffffffff
        def known_folder():
            e.w64(e.arg(3), e.new_wstr(e.docs)); return 0
        def create_dir():
            pth = e.wstr(e.arg(0))
            if pth in e.vdirs or pth in e.vfs: return 0
            e.vdirs.add(pth); return 1
        def file_attr():
            pth = e.wstr(e.arg(0))
            if pth in e.vdirs or pth == e.docs: return 0x10
            if pth in e.vfs: return 0x80
            return 0xffffffff
        def file_attr_ex():  # 中身の長さと、中身から作った日時
            pth = e.wstr(e.arg(0))
            if pth not in e.vfs: return 0
            d = e.vfs[pth]
            e.mu.mem_write(e.arg(2), struct.pack('<9I', 0x80, 0, 0, 0, 0, zlib.crc32(bytes(d)), 1, 0, len(d))); return 1
        def create_file():
            pth, disp = e.wstr(e.arg(0)), e.arg(4) & 0xffffffff
            if disp == 1:  # CREATE_NEW
                d = pth.rsplit('\\', 1)[0]
                if pth in e.vfs or d not in e.vdirs: return INVALID
                e.vfs[pth] = b''
            elif disp == 2:  # CREATE_ALWAYS
                d = pth.rsplit('\\', 1)[0]
                if d not in e.vdirs and d != e.docs: return INVALID
                e.vfs[pth] = b''
            elif disp == 3:  # OPEN_EXISTING
                if pth not in e.vfs: return INVALID
            else:
                return INVALID
            h = new_handle(); e.vfiles_open[h] = [pth, 0]; return h
        def file_size():
            f = e.vfiles_open.get(e.arg(0))
            if not f: return 0
            e.w64(e.arg(1), len(e.vfs[f[0]])); return 1
        def read_file():
            f = e.vfiles_open.get(e.arg(0))
            if not f: return 0
            data = e.vfs[f[0]][f[1]:f[1] + (e.arg(2) & 0xffffffff)]
            e.mu.mem_write(e.arg(1), data); f[1] += len(data)
            if e.arg(3): e.w32(e.arg(3), len(data))
            return 1
        def write_file():
            f = e.vfiles_open.get(e.arg(0))
            if not f or getattr(e, 'write_fails', False): return 0
            data = bytes(e.mu.mem_read(e.arg(1), e.arg(2) & 0xffffffff))
            e.vfs[f[0]] = e.vfs[f[0]] + data; f[1] += len(data)
            if e.arg(3): e.w32(e.arg(3), len(data))
            return 1
        def close_handle():
            e.vfiles_open.pop(e.arg(0), None); return 1
        def delete_file():
            return 1 if e.vfs.pop(e.wstr(e.arg(0)), None) is not None else 0
        def move_file():  # 1.8.2: 隣に書いてから名前を置き換える (MOVEFILE_REPLACE_EXISTING = 1)
            src, dst = e.wstr(e.arg(0)), e.wstr(e.arg(1))
            if getattr(e, 'move_fails', False) or src not in e.vfs or (dst in e.vfs and not e.arg(2) & 1): return 0
            e.vfs[dst] = e.vfs.pop(src); return 1
        def local_time():
            # SYSTEMTIME: 年, 月, 曜日, 日, 時, 分, 秒, ミリ秒
            e.mu.mem_write(e.arg(0), struct.pack('<8H', *getattr(e, 'now', (2026, 12, 6, 19, 16, 5, 9, 0))))
            return 0
        # 1.6.1 保存の窓: e.save_choice (None ならキャンセル) を選んだことにする。出したときの初めの場所・名前は e.save_dialogs に
        e.timers = {}; e.save_dialogs = []; e.save_choice = None
        def set_timer():
            tid = 0x5000 + len(e.timers); e.timers[tid] = e.arg(3); return tid
        def kill_timer():
            return 1 if e.timers.pop(e.arg(1), None) is not None else 0
        def save_dialog():
            o = e.arg(0)
            buf, nmax = e.r64(o + 48), e.r32(o + 56)
            init = e.wstr(e.r64(o + 80)) if e.r64(o + 80) else None
            e.save_dialogs.append({'owner': e.r64(o + 8), 'dir': init, 'name': e.wstr(buf), 'title': e.wstr(e.r64(o + 88)),
                                   'defext': e.wstr(e.r64(o + 104)), 'flags': e.r32(o + 96)})
            if e.save_choice is None: return 0
            e.mu.mem_write(buf, (e.save_choice + '\0').encode('utf-16-le')); return 1
        table = {
            'SetTimer': set_timer, 'KillTimer': kill_timer, 'GetSaveFileNameW': save_dialog, 'CommDlgExtendedError': lambda: 0,
            'GetActiveWindow': lambda: 0x4242, 'IsWindow': lambda: 1,
            'SHGetKnownFolderPath': known_folder, 'CoTaskMemFree': lambda: 0, 'CreateDirectoryW': create_dir,
            'GetFileAttributesW': file_attr, 'GetFileAttributesExW': file_attr_ex, 'CreateFileW': create_file, 'GetFileSizeEx': file_size, 'ReadFile': read_file,
            'WriteFile': write_file, 'DeleteFileW': delete_file, 'MoveFileExW': move_file, 'GetLocalTime': local_time,
            'malloc': malloc_track, 'calloc': calloc, 'realloc': realloc, 'free': None, '_strdup': None,
            'memcpy': memcpy, 'memmove': memcpy, 'memset': memset, 'memcmp': memcmp, 'memchr': memchr,
            'strlen': strlen, 'wcslen': wcslen, 'strcmp': strcmp, 'strncmp': strncmp, 'wcscmp': wcscmp, 'strchr': strchr,
            '_hypot': hypot, 'tan': tan, 'log10': log10, 'atoi': atoi, 'strtoul': strtoul, 'isalpha': isalpha, 'isspace': isspace,
            '_errno': lambda: e.errno, '__iob_func': lambda: e.iob, 'localeconv': lambda: e.lconv,
            '___lc_codepage_func': lambda: 65001, '___mb_cur_max_func': lambda: 4,
            'abort': stop, 'exit': stop, '_amsg_exit': stop,
            '_initterm': None,  # 下で差し替え
            'TlsAlloc': tls_alloc, 'TlsGetValue': tls_get, 'TlsSetValue': tls_set,
            'GetCurrentThreadId': lambda: getattr(e, 'thread_id', None) or 1, 'GetCurrentProcessId': lambda: 1,
            'GetCurrentThread': lambda: 0xfffffffffffffffe, 'GetCurrentProcess': lambda: 0xffffffffffffffff,
            'CreateEventA': new_handle, 'CreateSemaphoreA': new_handle, 'AddVectoredExceptionHandler': new_handle,
            'GetModuleHandleW': lambda: e.base, 'VirtualQuery': vquery, 'VirtualProtect': vprotect,
            'MultiByteToWideChar': mb2wc, 'WideCharToMultiByte': wc2mb,
            'D3DCompile': d3dcompile, 'TryEnterCriticalSection': lambda: 1, 'WaitForSingleObject': lambda: 0,
            'SetEvent': lambda: 1, 'ResetEvent': lambda: 1, 'ReleaseSemaphore': lambda: 1, 'GetHandleInformation': lambda: 1,
            'DuplicateHandle': lambda: 1, 'CloseHandle': close_handle, 'GetTickCount64': lambda: 1000,
        }
        for imp_dll in self.pe.DIRECTORY_ENTRY_IMPORT:
            for imp in imp_dll.imports:
                nm = (imp.name or b'?').decode()
                if nm == '_initterm':
                    a = 0x10000100
                else:
                    a = self.stub(nm, table.get(nm))
                self.w64(imp.address, a)

    def ri32_(self, v):
        v &= 0xffffffff
        return v - (1 << 32) if v & 0x80000000 else v

    # ---- fake COM
    def new_obj(self, kind, attrs):
        obj = self.alloc(64)
        vt = self.vtables.get(kind) if hasattr(self, 'vtables') else None
        if vt is None:
            vt = self.make_vtable(kind)
        self.w64(obj, vt)
        attrs = dict(attrs); attrs['kind'] = kind; attrs['id'] = len(self.objs)
        self.objs[obj] = attrs
        return obj

    def make_vtable(self, kind):
        if not hasattr(self, 'vtables'): self.vtables = {}
        n = 160
        vt = self.alloc(8 * n)
        for i in range(n):
            self.w64(vt + 8 * i, self.stub(f'{kind}.{i}', (lambda k=kind, idx=i: self.com(k, idx))))
        self.vtables[kind] = vt
        return vt

    def com(self, kind, idx):
        e = self
        this = e.arg(0)
        o = e.objs.get(this, {})
        if idx == 0:  # QueryInterface
            if e.arg(2): e.w64(e.arg(2), 0)
            return 0x80004002
        if idx in (1, 2): return 1
        if kind == 'blob':
            if idx == 3: return o['buf']
            if idx == 4: return o['size']
        if kind in ('tex', 'srv', 'uav', 'buf', 'cs', 'sampler', 'query', 'device', 'ctx') and idx == 3 and kind != 'device':
            e.w64(e.arg(1), e.device); return 0
        if kind == 'tex' and idx == 10:  # GetDesc
            d = o['desc']; e.mu.mem_write(e.arg(1), struct.pack('<11I', *d)); return 0
        if kind == 'device':
            if idx == 3:  # CreateBuffer(desc, init, out)
                bw = e.r32(e.arg(0 + 1))
                ob = e.new_obj('buf', {'size': bw}); e.w64(e.arg(3), ob); return 0
            if idx == 5:  # CreateTexture2D(desc, init, out)
                d = struct.unpack('<11I', e.mu.mem_read(e.arg(1), 44))
                limit = getattr(e, 'texture_limit', 0)  # 1 枚がこのバイト数より大きいと、メモリ不足で作れないことにする (1.10.0)
                if limit and d[0] * d[1] * (16 if d[4] == 2 else 8) > limit: return 0x8007000E
                t = e.new_obj('tex', {'desc': list(d), 'w': d[0], 'h': d[1]}); e.w64(e.arg(3), t); return 0
            if idx in (7, 8):  # CreateSRV / CreateUAV (res, desc, out)
                v = e.new_obj('srv' if idx == 7 else 'uav', {'res': e.arg(1)}); e.w64(e.arg(3), v); return 0
            if idx == 18:  # CreateComputeShader(code, len, linkage, out)
                name = e.cstr(e.arg(1)).decode()[3:]
                c = e.new_obj('cs', {'name': name}); e.w64(e.arg(4), c); return 0
            if idx == 23:
                desc = bytes(e.mu.mem_read(e.arg(1), 52)).hex()
                s = e.new_obj('sampler', {'desc': desc}); e.w64(e.arg(2), s)
                e.samplers.append(desc); return 0
            if idx == 24:
                q = e.new_obj('query', {}); e.w64(e.arg(2), q); return 0
            if idx == 37: return 0xb000
            if idx == 38: return 0
            if idx == 40: e.w64(e.arg(1), e.ctx); return 0
            return 0
        if kind == 'ctx':
            st = e.state
            if idx == 48:  # UpdateSubresource(res, sub, box, data, rowpitch, depthpitch)
                res = e.arg(1); data = e.arg(4)
                size = e.objs[res].get('size', 0)
                if 'h' in e.objs[res]: size = e.ri32_(e.arg(5)) * e.objs[res]['h']  # 画像 (1.8.0 の形の表)
                e.objs[res]['data'] = bytes(e.mu.mem_read(data, size)); return 0
            if idx == 67:  # CSSetShaderResources(start, n, ptrs)
                s, n, p = e.arg(1), e.arg(2), e.arg(3)
                for i in range(n): st['srv'][s + i] = e.r64(p + 8 * i) if p else 0
                return 0
            if idx == 68:
                s, n, p = e.arg(1), e.arg(2), e.arg(3)
                for i in range(n): st['uav'][s + i] = e.r64(p + 8 * i) if p else 0
                return 0
            if idx == 69: st['cs'] = e.arg(1); return 0
            if idx == 14:  # Map(res, sub, type, flags, out)
                res = e.arg(1); size = e.objs[res].get('size', 0x10000)
                if e.map_content and e.objs[res].get('from', '').startswith('res:'):
                    # 本体の画像を CPU に読む (1.8.0)。中身は map_content(role, w, h) → (h, w, 4) の float16
                    o2 = e.objs[res]; data = e.map_content(o2['from'], o2['w'], o2['h']).astype('<f2').tobytes()
                    buf = e.alloc(len(data)); e.mu.mem_write(buf, data); e.map_reads.append(o2['from'])
                    out = e.arg(5); e.w64(out, buf); e.w32(out + 8, o2['w'] * 8); e.w32(out + 12, len(data)); return 0
                if e.gpu_read and e.objs[res].get('from') == '':
                    # シェーダが書いた画像を CPU に読む (1.9.0)。中身は、ここまでの記録を本当に動かして作る (replay.attach)
                    o2 = e.objs[res]; data = e.gpu_read(res).astype('<f2').tobytes()
                    buf = e.alloc(len(data)); e.mu.mem_write(buf, data); e.map_reads.append('gpu')
                    out = e.arg(5); e.w64(out, buf); e.w32(out + 8, o2['w'] * 8); e.w32(out + 12, len(data)); return 0
                buf = e.objs[res].setdefault('map', e.alloc(max(size, 16)))
                out = e.arg(5)
                e.w64(out, buf); e.w32(out + 8, size); e.w32(out + 12, size); return 0
            if idx == 15:
                res = e.arg(1); o2 = e.objs[res]
                if 'map' in o2: o2['data'] = bytes(e.mu.mem_read(o2['map'], o2.get('size', 0)))
                return 0
            if idx in (46, 47):  # CopySubresourceRegion / CopyResource
                dst = e.arg(1); src = e.arg(3) if idx == 47 and False else (e.arg(2) if idx == 47 else e.arg(6))
                if idx == 46:
                    box = e.arg(8)
                    bx = list(struct.unpack('<6I', e.mu.mem_read(box, 24))) if box else None
                    ev = {'op': 'copyregion', 'dstxy': [e.ri32_(e.arg(3)), e.ri32_(e.arg(4))], 'box': bx}
                else:
                    ev = {'op': 'copy'}
                ev['dst'] = e.tex_label(dst); ev['src'] = e.tex_label(src)
                e.objs[dst]['from'] = e.objs[src].get('role') or ''
                e.events.append(ev)
                if getattr(e, 'tracing', False): e.trace.append(dict(ev, dst=dst, src=src))
                e.writer[dst] = 'copy%d' % len(e.events)
                return 0
            if idx in (51, 52):
                e.events.append({'op': 'clear', 'uav': e.tex_label(e.objs[e.arg(1)]['res'])})
                if getattr(e, 'tracing', False):
                    e.trace.append({'op': 'clear', 'dst': e.objs[e.arg(1)]['res'],
                                    'value': list(struct.unpack('<4f' if idx == 52 else '<4I', e.mu.mem_read(e.arg(2), 16)))})
                return 0
            if idx == 71:
                s, n, p = e.arg(1), e.arg(2), e.arg(3)
                if n and p: st['cb'] = e.r64(p)
                return 0
            if idx == 41:  # Dispatch
                e.record_dispatch(e.arg(1), e.arg(2), e.arg(3)); return 0
            return 0
        return 0

    def tex_label(self, t):
        o = self.objs.get(t)
        if not o: return None
        d = o['desc']
        return {'w': o['w'], 'h': o['h'], 'fmt': d[4], 'from': self.writer.get(t, o.get('role', 'new'))}

    def record_dispatch(self, x, y, z):
        st = self.state
        def tex_of(view):
            if not view: return None
            return self.objs[view]['res']
        srvs = {}
        for i, v in st['srv'].items():
            t = tex_of(v)
            if t:
                o = self.objs[t]
                srvs[i] = {'w': o['w'], 'h': o['h'], 'fmt': o['desc'][4], 'from': self.writer.get(t, o.get('role', 'host'))}
        uavs = {}
        idx = len(self.passes)
        for i, v in st['uav'].items():
            t = tex_of(v)
            if t:
                o = self.objs[t]
                uavs[i] = {'w': o['w'], 'h': o['h'], 'fmt': o['desc'][4], 'role': o.get('role')}
                self.writer[t] = idx
        cb = self.objs[st['cb']].get('data', b'') if st.get('cb') else b''
        self.events.append({'op': 'dispatch', 'i': idx})
        if getattr(self, 'tracing', False):  # replay.py 用: どのテクスチャを読み書きしたか (比べるときには使わない)
            self.trace.append({'op': 'dispatch', 'cs': self.objs[st['cs']]['name'], 'groups': [x, y, z], 'cb': cb,
                               'srv': {i: tex_of(v) for i, v in st['srv'].items() if v},
                               'uav': {i: tex_of(v) for i, v in st['uav'].items() if v}})
        self.passes.append({'cs': self.objs[st['cs']]['name'] if st.get('cs') else None, 'groups': [x, y, z],
                            'srv': srvs, 'uav': uavs, 'cb': cb.hex()})

    # ---- plugin
    def init(self):
        ep = self.base + self.pe.OPTIONAL_HEADER.AddressOfEntryPoint
        self.call(ep, self.base, 1, 0)
        exports = {s.name.decode(): self.base + s.address for s in self.pe.DIRECTORY_ENTRY_EXPORT.symbols}
        self.exports = exports
        # logger
        lg = self.alloc(64)
        for i in range(6):
            self.w64(lg + 8 * i, self.stub(f'log{i}', (lambda k=i: self.log.append(f'{k}:' + self.wstr(self.arg(1))))))
        self.call(exports['InitializeLogger'], lg)
        self.call(exports['InitializePlugin'], 2003300)
        self.table = self.call(exports['GetFilterPluginTable'])
        self.items = {}
        self.item_list = []
        p = self.r64(self.table + 32)
        group = ''
        names = []
        while True:
            it = self.r64(p)
            if not it: break
            t = self.wstr(self.r64(it)); n = self.wstr(self.r64(it + 8))
            if t == 'group': group = n
            names.append((t, n, group, it))
            p += 8
        from collections import Counter
        cnt = Counter(n for t, n, g, it in names if t not in ('group', 'hiderule'))
        for t, n, g, it in names:
            self.item_list.append((t, n, g))
            if t in ('group', 'hiderule'): continue
            key = n if cnt[n] == 1 else f'{g}/{n}'
            self.items[key] = (t, it)
        self.proc = self.r64(self.table + 40)
        self.device = self.new_obj('device', {})
        self.ctx = self.new_obj('ctx', {})
        self.defaults = {n: self.get_item(n) for n in self.items}

    def get_item(self, n):
        t, it = self.items[n]
        if t == 'track2': return self.rd(it + 16)
        if t == 'check': return self.r8(it + 16)
        if t == 'select': return self.ri32_(self.r32(it + 16))
        if t == 'color2': return self.r32(it + 16) & 0xffffff
        if t == 'file':
            p = self.r64(it + 16)
            return self.wstr(p) if p else ''
        return None

    def set_item(self, n, v):
        t, it = self.items[n]
        if t == 'track2': self.wd(it + 16, float(v))
        elif t == 'check': self.mu.mem_write(it + 16, bytes([1 if v else 0]))
        elif t == 'select': self.w32(it + 16, int(v))
        elif t == 'color2': self.w32(it + 16, (int(v) & 0xffffff) | 0xff000000)
        elif t == 'file': self.w64(it + 16, self.new_wstr(v) if v else 0)

    def run_frame(self, settings, w=640, h=360, is_filter=False, time=1.25, index=0, effect_id=77):
        self.passes = []; self.writer = {}; self.events = []; self.host_calls = []; self.trace = []
        self.state = {'srv': {}, 'uav': {}, 'cs': 0, 'cb': 0}
        self.resources = {}
        video = self._make_video(settings, w, h, is_filter, time, index, effect_id)
        self.log = []
        self.call(self.proc, video)
        return self.passes

    def run_nested(self, settings, w=640, h=360, is_filter=False, time=1.25, index=0, effect_id=78, thread=None):
        """画像を写す呼び出しの中 (on_copy) から、本体がこの DLL の描画をもう 1 度呼ぶ場面 (1.9.0)。
        項目の値は書き換わったまま、外側の絵のテクスチャは作り直される (前のものの中身はもう当てにできない) とみなす"""
        outer, outer_set = self.cur_img, set_image_data_ref[0]
        video = self._make_video(settings, w, h, is_filter, time, index, effect_id)
        self.nested_call(self.proc, video, thread=thread)
        o = self.objs[outer]
        self.cur_img = self.src_img = self.new_obj('tex', dict(o))
        o['role'] = 'stale'
        set_image_data_ref[0] = outer_set

    def _make_video(self, settings, w, h, is_filter, time, index, effect_id):
        for n, v in self.defaults.items():
            if v is not None: self.set_item(n, v)
        for n, v in settings.items(): self.set_item(n, v)
        src = self.new_obj('tex', {'desc': [w, h, 1, 1, 10, 1, 0, 0, 0xa8, 0, 0], 'w': w, 'h': h, 'role': 'src'})
        self.cur_img = src
        self.src_img = src
        self.dst_made = None
        def get_tex(): return self.cur_img
        def set_image_data():
            nw, nh = self.ri32_(self.arg(1)), self.ri32_(self.arg(2))
            self.cur_img = self.new_obj('tex', {'desc': [nw, nh, 1, 1, 10, 1, 0, 0, 0xa8, 0, 0], 'w': nw, 'h': nh, 'role': 'dst'})
        scene = self.alloc(64); self.mu.mem_write(scene, struct.pack('<8i', 1920, 1080, 60, 1, 48000, 0, 0, 0))
        obj = self.alloc(128)
        self.w64(obj, 1); self.w32(obj + 8, int(time * 60)); self.w32(obj + 12, 600); self.wd(obj + 16, time); self.wd(obj + 24, 10.0)
        self.w32(obj + 32, w); self.w32(obj + 36, h); self.w64(obj + 64, effect_id); self.w32(obj + 72, 1 if is_filter else 0)
        self.w32(obj + 76, 3); self.w32(obj + 80, index); self.w32(obj + 84, 1); self.w32(obj + 96, 3)
        video = self.alloc(0x400)
        self.w64(video, scene); self.w64(video + 8, obj)
        if not hasattr(self, '_st_get'):
            self._st_get = self.stub('get_image_texture2d', lambda: self.cur_img)
            self._st_set = self.stub('set_image_data', lambda: set_image_data_ref[0]())
        set_image_data_ref[0] = set_image_data
        self.w64(video + 24, self._st_set); self.w64(video + 32, self._st_get)
        if getattr(self, 'host_layers', None) is not None:
            if not hasattr(self, '_st_gop'):
                self._st_gop = self.stub('get_output_image_param', lambda: self._get_param())
                self._st_gio = self.stub('get_image_object', lambda: self._get_obj())
                self._st_grt = self.stub('get_image_resource_texture2d', lambda: self._get_res())
                self._st_cir = self.stub('copy_image_resource', lambda: self._copy_res())
            self.w64(video + 64, self._st_gop); self.w64(video + 72, self._st_gio)
            self.w64(video + 152, self._st_grt); self.w64(video + 160, self._st_cir)
        return video

set_image_data_ref = [None]

# 偽の本体: レイヤーの画像・画像ファイル・オブジェクトの位置
def _pose(self, h):
    if h == 0: return (12.0, -7.0, 0.0, 0.0, 0.0, 15.0, 1.1, 0.9, 1.0, 0.0, 0.0, 0.0, 1.0)
    L = h - 0x5000
    return (30.0 * L - 40.0, 11.0 * L, 0.0, 0.0, 0.0, 7.0 * L, 1.0 + 0.1 * L, 1.2 - 0.05 * L, 1.0, 0, 0, 0, 1.0)
def _get_param(self):
    h, buf, n = self.arg(0), self.arg(2), self.ri32_(self.arg(3))
    self.mu.mem_write(buf, struct.pack('<13f', *_pose(self, h))[:n])
    self.host_calls.append(('param', h))
    return 1
def _get_obj(self):
    L = self.ri32_(self.arg(0))
    self.host_calls.append(('obj', L))
    return 0x5000 + L if L in self.host_layers else 0
def _get_res(self):
    name = self.wstr(self.arg(0))
    return self.resources.get(name, 0)
def _copy_res(self):
    dst, src = self.wstr(self.arg(0)), self.wstr(self.arg(1))
    self.host_calls.append(('copy', dst, src))
    if self.on_copy: self.on_copy(dst, src)
    if src.startswith('layer:'):
        if src.endswith('+') and not self.layer_effects: return 0
        L = int(src[6:].rstrip('+'))
        if L not in self.host_layers: return 0
        w, h = self.host_layers[L]
    elif src.startswith('image:'):
        hsh = sum(ord(c) for c in src)
        w, h = self.image_sizes.get(src[6:], (200 + hsh % 300, 150 + (hsh * 7) % 200))
    else:
        return 0
    t = self.new_obj('tex', {'desc': [w, h, 1, 1, 10, 1, 0, 0, 0x8, 0, 0], 'w': w, 'h': h, 'role': 'res:' + src})
    self.resources[dst] = t
    return 1
Emu._get_param = _get_param; Emu._get_obj = _get_obj; Emu._get_res = _get_res; Emu._copy_res = _copy_res

if __name__ == '__main__':
    e = Emu(sys.argv[1]); e.init()
    print('items', len(e.items), 'log', e.log)
    ps = e.run_frame({})
    for p in ps: print(p['cs'], p['groups'], {k: (v['w'], v['h'], v['from']) for k, v in p['srv'].items()}, {k: (v['w'], v['h']) for k, v in p['uav'].items()})
    print('log', e.log)

def _select_options(self, key):
    t, it = self.items[key]
    lst = self.r64(it + 24); out = []
    while lst:
        nm = self.r64(lst)
        if not nm: break
        out.append((self.wstr(nm), self.ri32_(self.r32(lst + 8)))); lst += 16
    return out
def _track_range(self, key):
    t, it = self.items[key]
    return self.rd(it + 24), self.rd(it + 32), self.rd(it + 40)
Emu.select_options = _select_options
Emu.track_range = _track_range

# ボタン: 偽の EDIT_SECTION で押して、本体へ書いた値を記録する
def _press(self, button_name, host_values, effect='Lumina Glow'):
    it = None
    for t, n, g, addr in self._raw_items():
        if t == 'button' and (n == button_name or f'{g}/{n}' == button_name):
            it = addr; break
    assert it, button_name
    self.host_values = dict(host_values)
    self.btn_calls = []
    if not hasattr(self, '_st_getv'):
        def getv():
            k = self.wstr(self.arg(2))
            self.btn_calls.append(('get', k))
            v = self.host_values.get(k)
            if v is None: return 0
            return self.new_cstr(v)
        def setv():
            k = self.wstr(self.arg(2)); v = self.cstr(self.arg(3)).decode('utf-8', 'replace')
            self.btn_calls.append(('set', k, v))
            if getattr(self, 'refuse_moving', False) and self.items[k][0] == 'track2' and ',' in v: return 0  # 動きの値を受け付けない本体
            if getattr(self, 'fail_left', 0) > 0 or k in getattr(self, 'fail_keys', ()):
                self.fail_left = getattr(self, 'fail_left', 0) - 1
                return 0
            self.host_values[k] = v
            return 1
        self._st_getv = self.stub('get_object_item_value', getv)
        self._st_setv = self.stub('set_object_item_value', setv)
        self.edit = self.alloc(0x200)
        self.w64(self.edit + 48, self._st_getv); self.w64(self.edit + 56, self._st_setv)
        self._st_alias = self.stub('get_object_alias', lambda: self.new_cstr(self.alias_text) if getattr(self, 'alias_text', None) is not None else 0)
        self.w64(self.edit + 40, self._st_alias)
    cb2 = self.r64(it + 24); cb = self.r64(it + 16)
    self.log = []
    name_p = self.new_wstr(button_name.split('/')[-1])
    if cb2: self.call(cb2, self.edit, 0x7777, self.new_wstr(effect), name_p)
    elif cb: self.call(cb, self.edit)
    return self.btn_calls, list(self.log)
def _raw_items(self):
    out = []; p = self.r64(self.table + 32); g = ''
    while True:
        it = self.r64(p)
        if not it: break
        t = self.wstr(self.r64(it)); n = self.wstr(self.r64(it + 8))
        if t == 'group': g = n
        out.append((t, n, g, it)); p += 8
    return out
def _fire_timers(self):
    # 本体のメッセージの処理の代わり: 溜まったスレッドのタイマーを呼ぶ (TIMERPROC(hwnd, WM_TIMER, id, time))
    n = 0
    while self.timers:
        tid, proc = next(iter(self.timers.items()))
        self.call(proc, 0, 0x113, tid, 0); n += 1
        self.timers.pop(tid, None)
    return n
Emu.press = _press; Emu._raw_items = _raw_items; Emu.fire_timers = _fire_timers
