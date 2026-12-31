"""The own updater of our games against a server on this PC: the signed update list first, GitHub second, else start with what is there.

    python update-list-test.py <game> --old <the exe players have> --new <folder with the assets> --next <folder with the assets>
                               [--work <folder>] [--keep] [case ...]

One file for every game that has updatelist.h (GAMES below); --new and --next are two builds of this source with made-up versions, for example
9.0.0 and 9.0.1. The old exe is copied and updates from GitHub's form (it knows nothing else) to --new; that copy then goes through the cases
with --next. Never the real GitHub, list, key, profile or game: the test makes its own key for every run, every exe gets its own home folder,
and everything runs on an invisible desktop. Exit code 0 = all right.
"""
import argparse, ctypes as C, ctypes.wintypes as W, hashlib, http.server, json, os, re, shutil, socket, subprocess, sys, threading, time
from urllib.parse import unquote

T0 = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
CLOSED = 'http://127.0.0.1:9/'
# repo, prefix of the test variables, variable + form of GitHub's address, other variables, the file that says the version, how it runs
GAMES = {
    'gta2': ('gta2-online', 'GTA2_TEST_', 'GTA2_UPDATE_URL', 'releases', lambda h: {'GTA2_TEST': '1', 'GTA2_SAVES': h + r'\saves'}),
    'death-rally': ('death-rally-online', 'DR_TEST_', 'DR_UPDATE_URL', 'releases/latest', lambda h: {'DR_TEST': '1', 'DR_PROFILE': h + r'\profile'}),
    'generals-zero-hour': ('generals-zero-hour-online', 'ZHO_TEST_', 'ZHO_UPDATE_URL', 'releases', lambda h: {'ZHO_TEST': '1', 'ZHO_SAVES': h + r'\saves'}),
    'fifa-98': ('fifa98-online', 'FIFA98_TEST_', 'FIFA98_UPDATE_URL', 'releases/latest', lambda h: {'FIFA98_DOCS': h}),
    'swat-4': ('swat-4-online', 'SWAT4ONLINE_TEST_', 'SWAT4ONLINE_UPDATE_URL', 'download', lambda h: {'SWAT4ONLINE_TESTMODE': '1', 'SWAT4ONLINE_HOME': h + r'\swat'}),
    'flatout-2': ('flatout-2-online', 'FO2_TEST_', 'FO2_UPDATE_URL', 'download', lambda h: {'FO2_TEST': '1', 'FO2_HOME': h + r'\fo2'}),
}


def rd(p):
    with open(p, 'rb') as f: return f.read()
def sha(b): return hashlib.sha256(b).hexdigest()
def digest(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        while b := f.read(1 << 24): h.update(b)
    return h.hexdigest()


# ---------------------------------------------------------------- a signed list, with a key of this run
nt = C.WinDLL('bcrypt')
class Key:
    def __init__(self):
        self.alg, self.key, buf, n = C.c_void_p(), C.c_void_p(), C.create_string_buffer(104), W.ULONG()
        for st in (nt.BCryptOpenAlgorithmProvider(C.byref(self.alg), 'ECDSA_P256', None, 0), nt.BCryptGenerateKeyPair(self.alg, C.byref(self.key), 256, 0), nt.BCryptFinalizeKeyPair(self.key, 0),
                   nt.BCryptExportKey(self.key, None, 'ECCPUBLICBLOB', buf, 104, C.byref(n), 0)): assert st == 0, hex(st & 0xffffffff)
        self.public = buf.raw[8:72].hex()
    def sign(self, body):
        sig, n = C.create_string_buffer(64), W.ULONG()
        assert nt.BCryptSignHash(self.key, None, hashlib.sha256(body).digest(), 32, sig, 64, C.byref(n), 0) == 0
        return b'updates 1 ' + sig.raw.hex().encode() + b'\n' + body


# ---------------------------------------------------------------- the server: /l/ is the list's address, /g/ GitHub. how[...] says what a side does
class Server:
    def __init__(self, repo):
        me = self; self.repo, self.log, self.how, self.list, self.release, self.bad, self.stop = repo, [], {}, b'', None, {}, threading.Event()
        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a): pass
            def do_GET(self):
                try: me.answer(self)
                except OSError: pass
        class S(http.server.ThreadingHTTPServer):
            daemon_threads = True; request_queue_size = 50
            def handle_error(self, *a): pass
        self.srv = {s: S(('127.0.0.1', 0), H) for s in 'lg'}      # two servers: a silent one is remembered by its address
        for x in self.srv.values(): threading.Thread(target=x.serve_forever, daemon=True).start()
        self.url = {s: f'http://127.0.0.1:{x.server_address[1]}/' for s, x in self.srv.items()}
    def answer(self, h):
        side = 'l' if h.server is self.srv['l'] else 'g'; p = unquote(h.path.split('?')[0]); name = p.rsplit('/', 1)[1]; how = self.how.get(side, 'good'); self.log.append((side, p, h.headers.get('Range')))
        if how == 'files silent': how = 'silent' if name != 'list.json' else 'good'
        if how == 'silent': self.stop.wait(120); return
        if how == 'drip':
            h.send_response(200); h.send_header('Content-Length', '5000'); h.end_headers()
            while not self.stop.wait(.5): h.wfile.write(b'u'); h.wfile.flush()
            return
        if side == 'l': b = self.list if p == '/list.json' else self.release[1].get(name) if p == f'/r/{self.repo}/{self.release[0]}/{name}' else None
        elif p.startswith('/api/'): one = self.api(); b = json.dumps(one if p.endswith('/latest') else [one], indent=2).encode()
        else: b = self.release[1].get(name)
        if b is None: h.send_response(404); h.send_header('Content-Length', '0'); return h.end_headers()
        b = self.bad.get((side, name), lambda x: x)(b); r = h.headers.get('Range'); code, n = 200, len(b)
        if r: x, y = r.split('=')[1].split('-'); y = min(int(y or n), n - 1); code, b = 206, b[int(x):y + 1]
        h.send_response(code); h.send_header('Content-Length', str(len(b)))
        if r: h.send_header('Content-Range', f'bytes {x}-{y}/{n}')
        h.end_headers(); half = self.how.get('half') == (side, name); h.wfile.write(b[:len(b) // 2] if half else b)
        if half: h.wfile.flush(); h.connection.shutdown(socket.SHUT_RDWR)
    def api(self):      # GitHub's order of the fields: digest before the address
        v, a = self.release
        return {'tag_name': 'v' + v, 'name': 'v' + v, 'draft': False, 'prerelease': self.repo.startswith('generals'),      # that mod has only pre-releases
                 'assets': [{'name': n, 'size': len(b), 'digest': 'sha256:' + sha(b), 'browser_download_url': f'{self.url["g"]}f/{n}'} for n, b in sorted(a.items())]}
    def make(self, key, version, assets, serial=7, checked=None, change=None):
        rel = [{'version': version, 'tag': 'v' + version, 'time': T0, 'pre': self.repo.startswith('generals'), 'notes': 'a "test"\nwith two lines', 'assets': [{'name': n, 'size': len(b), 'sha256': sha(b)} for n, b in sorted(assets.items())]},
               {'version': '0.0.1', 'tag': 'v0.0.1', 'time': T0, 'notes': 'old'}]
        j = {'format': 1, 'serial': serial, 'repos': {self.repo: {'latest': version, 'checked': checked or T0, 'more': False, 'releases': rel}}}
        raw = key.sign(json.dumps(j, separators=(',', ':'), sort_keys=True).encode()); return change(raw) if change else raw


# ---------------------------------------------------------------- one program on a desktop nobody sees
class SI(C.Structure):
    _fields_ = [('cb', W.DWORD), ('r', W.LPWSTR), ('desktop', W.LPWSTR), ('title', W.LPWSTR), ('x', W.DWORD * 7), ('flags', W.DWORD), ('show', W.WORD), ('r2', W.WORD), ('r3', C.c_void_p), ('h', W.HANDLE * 3)]
class PI(C.Structure): _fields_ = [('p', W.HANDLE), ('t', W.HANDLE), ('pid', W.DWORD), ('tid', W.DWORD)]
k32, u32 = C.WinDLL('kernel32', use_last_error=True), C.WinDLL('user32', use_last_error=True)
u32.CreateDesktopW.restype = k32.OpenProcess.restype = k32.CreateFileW.restype = W.HANDLE; k32.CreateFileW.argtypes = [W.LPCWSTR, W.DWORD, W.DWORD, C.c_void_p, W.DWORD, W.DWORD, W.HANDLE]; u32.CreateDesktopW.argtypes = [W.LPCWSTR, C.c_void_p, C.c_void_p, W.DWORD, W.DWORD, C.c_void_p]
k32.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]; k32.GetExitCodeProcess.argtypes = [W.HANDLE, C.POINTER(W.DWORD)]; k32.CloseHandle.argtypes = [W.HANDLE]
k32.QueryFullProcessImageNameW.argtypes = [W.HANDLE, W.DWORD, W.LPWSTR, C.POINTER(W.DWORD)]; k32.TerminateProcess.argtypes = [W.HANDLE, W.UINT]
DESK = u32.CreateDesktopW('update-list-test', None, None, 0, 0x01FF | 0x000F0000, None)
def running(folder, kill=False):        # the programs that run from this test's own folder, and only those
    a, n, out = (W.DWORD * 8192)(), W.DWORD(), 0; C.WinDLL('psapi').EnumProcesses(a, C.sizeof(a), C.byref(n))
    for pid in a[:n.value // 4]:
        h = k32.OpenProcess(0x1001, False, pid)
        if not h: continue
        s, z = C.create_unicode_buffer(1024), W.DWORD(1024)
        if k32.QueryFullProcessImageNameW(h, 0, s, C.byref(z)) and s.value.lower().startswith(folder.lower()):
            out += 1
            if kill: k32.TerminateProcess(h, 99)
        k32.CloseHandle(h)
    return out
def run(folder, exe, args, env, limit=240):
    si, pi = SI(), PI(); si.cb = C.sizeof(SI); si.desktop = r'WinSta0\update-list-test'; block = C.create_unicode_buffer('\0'.join(f'{k}={v}' for k, v in sorted(env.items(), key=lambda x: x[0].upper())) + '\0\0')
    t = time.time(); assert k32.CreateProcessW(exe, C.create_unicode_buffer(f'"{exe}" {args}'), None, None, False, 0x08000400, block, os.path.dirname(exe), C.byref(si), C.byref(pi)), C.get_last_error()
    code = W.DWORD(998); late = k32.WaitForSingleObject(pi.p, int(limit * 1000)); k32.GetExitCodeProcess(pi.p, C.byref(code)); k32.CloseHandle(pi.p); k32.CloseHandle(pi.t)
    t = time.time() - t; end = time.time() + limit
    while running(folder) and time.time() < end and not late: time.sleep(.05)      # an updater that ends before the exe it started
    if late or running(folder): running(folder, True); time.sleep(.5); return 998, t, time.time()
    return code.value, t, time.time()
def version(path):
    v = C.WinDLL('version'); n = v.GetFileVersionInfoSizeW(path, None); b = C.create_string_buffer(n or 1); p, c = C.c_void_p(), W.UINT()
    if not n or not v.GetFileVersionInfoW(path, 0, n, b) or not v.VerQueryValueW(b, '\\', C.byref(p), C.byref(c)): return ''
    ms, ls = (C.c_uint32 * 4).from_address(p.value)[2:4]; return f'{ms >> 16}.{ms & 0xffff}.{ls >> 16}'


class Test:
    def __init__(self, a):
        self.a = a; self.repo, self.pre, self.var, self.form, self.more = GAMES[a.game]; self.swat = a.game == 'swat-4'
        self.root = os.path.abspath(a.work); shutil.rmtree(self.root, ignore_errors=True); os.makedirs(self.root + r'\game')
        self.exe = os.path.join(self.root, 'game', os.path.basename(a.old)); self.base = self.root + r'\base.exe'
        self.key, self.other, self.s, self.bad, self.n = Key(), Key(), Server(self.repo), [], 0
        self.new, self.next = ((self.ver(d), {n: rd(os.path.join(d, n)) for n in os.listdir(d)}) for d in (a.new, a.next))
    def ver(self, d): return json.loads(rd(os.path.join(d, 'twofly.json')))['version']
    def check(self, what, ok, more=''):
        print(('    ok    ' if ok else '    WRONG ') + what + (f'  [{more}]' if more != '' else ''), flush=True); self.bad += [] if ok else [what]
    def home(self, name=None):
        if not name: self.n += 1; name = f'h{self.n}'
        h = os.path.join(self.root, name)
        for x in (r'Documents', r'AppData\Local\Temp', r'AppData\Roaming', 'saves', 'profile', 'swat', 'fo2'): os.makedirs(os.path.join(h, x), exist_ok=True)
        if self.swat: open(h + r'\swat\cache', 'a').close()      # it has no update switch: with a file named cache the game itself cannot be put ready
        return h
    def start(self, *a, **k):
        for _ in range(4):
            c = self.start1(*a, **k)
            if 'de exe is in gebruik' not in self.text: break
            print('    (the exe was held by another program: SWAT 4 leaves the update for its next start)', flush=True); self.alone()
        return c
    def start1(self, h, lst='', gh='', args='--update-only', release=None, exe=None):
        """lst, gh: '' good, or silent, drip, files silent, closed, off (no list variable at all: the test feed only)."""
        s = self.s; s.log.clear(); s.how = {**{k: v for k, v in s.how.items() if k == 'half'}, 'l': lst or 'good', 'g': gh or 'good'}; s.release = release or self.next
        e = {k: v for k, v in os.environ.items() if not k.upper().startswith(('GTA2_', 'DR_', 'ZHO_', 'FIFA98_', 'SWAT4', 'FO2_', 'COD'))}; t = h + r'\AppData\Local\Temp'
        g = CLOSED if gh == 'closed' else s.url['g']; api = {'download': 'f/', 'releases': 'api/releases', 'releases/latest': 'api/releases/latest'}[self.form]
        e.update(USERPROFILE=h, APPDATA=h + r'\AppData\Roaming', LOCALAPPDATA=h + r'\AppData\Local', TEMP=t, TMP=t, **self.more(h)); e[self.var] = g + api
        if self.swat and lst == 'off': e['SWAT4ONLINE_UPDATEDIR'] = os.path.abspath(self.a.new)      # all that 0.1.9 knows; without it it asks the real GitHub
        if lst != 'off': e.update({self.pre + 'UPDATES': CLOSED if lst == 'closed' else s.url['l'], self.pre + 'UPDATES_KEY': self.key.public, self.pre + 'UPDATES_GITHUB': g + 'f/'})
        at = {p: rd(p) for p in self.logs(h)}; r = run(self.root + '\\', exe or self.exe, '' if self.swat else args, e)
        new = {p: rd(p) for p in self.logs(h)}      # one log goes on, another starts again
        self.text = '\n'.join((b[len(at[p]):] if p in at and b.startswith(at[p]) else b).decode('utf-8', 'replace') for p, b in new.items()); self.time = r[1]; return r[0]
    def logs(self, h): return [os.path.join(r, f) for r, _, fs in os.walk(h) for f in fs if f.endswith('.log')]
    def is_at(self, v): return version(self.exe) == v
    def put(self, src):
        for _ in range(120):
            try: shutil.copyfile(src, self.exe); return self.alone()
            except PermissionError: time.sleep(.5)
        raise SystemExit(self.exe + ' stays in use')
    def alone(self):      # a scanner or a sync client (Synology Drive) can hold a new file of 3 GB for a while: until nobody else has it open
        for _ in range(240):
            time.sleep(.5); h = k32.CreateFileW(self.exe, 0xC0000000, 0, None, 3, 0, None)
            if h not in (None, W.HANDLE(-1).value): k32.CloseHandle(h); return
        raise SystemExit(self.exe + ' stays in use')
    def fresh(self):
        self.put(self.base); [os.remove(os.path.join(self.root, 'game', f)) for f in os.listdir(self.root + r'\game') if f != os.path.basename(self.exe)]
    def report(self):
        if self.a.verbose or self.bad: print('\n'.join('      | ' + l[:190] for l in self.text.strip().splitlines()[-14:]))
    def updated(self, what, code, v, source=None):
        self.check(f'{what}: is {v} now', self.is_at(v) and (self.swat or code == 0), f'{version(self.exe)}, exit {code}, {self.time:.1f} s, list {sum(x[0] == "l" for x in self.s.log)} / GitHub {sum(x[0] == "g" for x in self.s.log)} questions')
        if source: other = 'g' if source == 'l' else 'l'; self.check('   the files came from ' + {'l': 'the list\'s address', 'g': 'GitHub'}[source], not any(x[0] == other for x in self.s.log), sorted({x[1] for x in self.s.log if x[0] == other}))
        self.report()
    def stays(self, what, code, limit=0):
        same = digest(self.exe) == self.was and os.listdir(self.root + r'\game') == [os.path.basename(self.exe)]
        self.check(f'{what}: starts with what is there', same and code != 998, f'exit {code}, {self.time:.1f} s, list {sum(x[0] == "l" for x in self.s.log)} / GitHub {sum(x[0] == "g" for x in self.s.log)} questions')
        if limit: self.check(f'   within {limit} s', self.time < limit, f'{self.time:.1f} s')
        self.report()

    # ---- the cases; every one starts from the --new version
    def c_list(self):
        self.s.list = self.s.make(self.key, *self.next); h = self.home(); c = self.start(h, gh='closed'); self.updated('list only (GitHub gone)', c, self.next[0], 'l'); d = digest(self.exe)
        c = self.start(h, gh='closed'); self.check('   again: up to date, nothing rewritten', digest(self.exe) == d and (self.swat or c == 0) and not any(re.search(r'\.(zip|pak|exe|dll|bin)$', x[1]) for x in self.s.log), f'exit {c}, {self.time:.1f} s')
    def c_both(self): self.s.list = self.s.make(self.key, *self.next); c = self.start(self.home()); self.updated('list and GitHub', c, self.next[0], 'l')
    def c_github(self): c = self.start(self.home(), lst='closed'); self.updated('GitHub only (list gone)', c, self.next[0], 'g')
    def c_neither(self): c = self.start(self.home(), 'closed', 'closed'); self.stays('neither', c, 13)
    def c_signature(self):
        for what, raw in (('signed by another key', self.s.make(self.other, *self.next)), ('changed after signing', self.s.make(self.key, *self.next).replace(b'"serial":7', b'"serial":8')), ('half a list', self.s.make(self.key, *self.next)[:400])):
            self.s.list = raw; c = self.start(self.home(), gh='closed'); self.stays(what + ', GitHub gone', c); self.check('   the log says why', 'the list is not used' in self.text)
        self.s.list = self.s.make(self.other, *self.next); c = self.start(self.home()); self.updated('signed by another key, GitHub there', c, self.next[0]); self.check('   no file from the list\'s address', not any(x[0] == 'l' and x[1] != '/list.json' for x in self.s.log))
    def c_wrongfile(self):
        big = max((n for n in self.next[1] if not n.endswith(('.txt', '.json')) or 'bin' in n), key=lambda n: len(self.next[1][n])); flip = lambda b: b[:len(b) // 2] + bytes([b[len(b) // 2] ^ 1]) + b[len(b) // 2 + 1:]
        if big.endswith('.pak'): flip = lambda b: bytes(x ^ 1 if i % 4096 == 5 else x for i, x in enumerate(b))      # only the parts that changed are fetched: wrong everywhere
        self.s.list = self.s.make(self.key, *self.next); self.s.bad = {('l', big): flip}; c = self.start(self.home()); self.updated(f'{big} is wrong next to the list, GitHub has the right one', c, self.next[0]); self.check('   that file was asked at GitHub', any(x[0] == 'g' and x[1].endswith(big) for x in self.s.log)); self.reset()
        self.s.bad = {('l', big): flip, ('g', big): flip}; c = self.start(self.home()); self.stays(f'{big} is wrong in both places', c); self.s.bad = {}
    def c_serial(self):
        h = self.home(); self.s.list = self.s.make(self.key, *self.new, serial=9); c = self.start(h, release=self.new, gh='closed'); self.stays('serial 9, up to date', c)
        for r, _, fs in os.walk(h):
            for f in fs:
                if f == 'updates-list.json': p = os.path.join(r, f); os.utime(p, (time.time() - 300,) * 2)       # else a list of the last minute is good enough
        self.s.list = self.s.make(self.key, *self.next, serial=8); c = self.start(h, gh='closed')
        if self.swat: self.check('(no folder for the last list in this test: cache is a file)', True); return
        self.stays('then a list with serial 8 that names a newer version', c); self.check('   the log says why', 'serial 8 is older than 9' in self.text)
    def c_half(self):
        big = max((n for n in self.next[1] if not n.endswith(('.txt', '.json'))), key=lambda n: len(self.next[1][n])); self.s.list = self.s.make(self.key, *self.next)
        self.s.how['half'] = ('l', big); c = self.start(self.home()); self.updated(f'half of {big} next to the list, all of it at GitHub', c, self.next[0]); self.reset(); self.s.how['half'] = ('l', 'list.json'); c = self.start(self.home()); self.s.how.pop('half'); self.updated('half a list, then GitHub', c, self.next[0])
    def c_older(self):
        old = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(time.time() - 3 * 86400)); self.s.list = self.s.make(self.key, *self.new, checked=old); c = self.start(self.home()); self.updated('a list of 3 days ago without the new release: GitHub counts', c, self.next[0])
    def c_silent(self):
        self.s.list = self.s.make(self.key, *self.next)
        for what, l, g in (('list silent, GitHub gone', 'silent', 'closed'), ('list gone, GitHub silent', 'closed', 'silent'), ('both silent', 'silent', 'silent'), ('both send a byte now and then', 'drip', 'drip'), ('the list answers, its files and GitHub do not', 'files silent', 'silent')):
            c = self.start(self.home(), l, g); self.stays(what, c, 12.5)
        c = self.start(self.home(), 'silent'); self.updated('list silent, GitHub good', c, self.next[0])
    def reset(self): running(self.root + '\\', True); self.fresh()

    def go(self):
        old = version(self.a.old); print(f'{self.a.game}: {old} (players) -> {self.new[0]} -> {self.next[0]}'); self.put(self.a.old)
        self.s.list = b''; c = self.start(self.home(), 'off', release=self.new); self.updated(f'the exe players have, {old}, from GitHub', c, self.new[0])
        if self.bad: return 1
        c = self.start(self.home(), 'off', release=self.new); left = [f for f in os.listdir(self.root + r'\game') if f != os.path.basename(self.exe)]; self.check('its next start: up to date, nothing left next to it', self.is_at(self.new[0]) and not left, left)
        shutil.copyfile(self.exe, self.base); self.was = digest(self.base)
        for n in self.a.case or [x[2:] for x in dir(self) if x.startswith('c_')]: print('  ' + n, flush=True); self.s.bad, self.s.how = {}, {}; self.reset(); getattr(self, 'c_' + n)()
        self.s.stop.set(); print(f'{self.a.game}: ' + (f'{len(self.bad)} WRONG' if self.bad else 'ALL RIGHT')); return 1 if self.bad else 0


if __name__ == '__main__':
    p = argparse.ArgumentParser(); p.add_argument('game', choices=GAMES); p.add_argument('--old', required=True); p.add_argument('--new', required=True); p.add_argument('--next', required=True)
    p.add_argument('--work', default='update-list-test.tmp'); p.add_argument('--keep', action='store_true'); p.add_argument('--verbose', action='store_true'); p.add_argument('case', nargs='*'); t = Test(p.parse_args()); r = t.go()
    if not t.a.keep: shutil.rmtree(t.root, ignore_errors=True)
    sys.exit(r)
