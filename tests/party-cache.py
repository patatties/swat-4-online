"""Windows, inside the isolated test runner (one case per invocation):
python party-cache.py <launcher> <current DLL> <older DLL> original|tss host|join repair|locked|fallback|redirect
Use a disposable installation and a project work directory as TEMP. Never touches the installed profile.
"""
import _winapi
import argparse
import ctypes as c
import hashlib
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def launch(cmd, env):
    # Own only this launcher and its children; stop at load, before playing.
    k = c.windll.kernel32
    k.CreateJobObjectW.restype = c.c_void_p
    job = c.c_void_p(k.CreateJobObjectW(None, None))
    assert job
    limits = (c.c_uint * 36)()
    limits[4] = 8192  # KILL_ON_JOB_CLOSE, 64-bit test runner
    assert k.SetInformationJobObject(job, 9, limits, c.sizeof(limits))
    ph, th, _, _ = _winapi.CreateProcess(str(cmd[0]), sp.list2cmdline(cmd), None, None, False,
                                        4 | sp.CREATE_NO_WINDOW, env, str(cmd[0].parent), sp.STARTUPINFO())
    try:
        if not k.AssignProcessToJobObject(job, c.c_void_p(ph)):
            _winapi.TerminateProcess(ph, 1)
            raise RuntimeError('cannot isolate launcher')
        assert c.windll.ntdll.NtResumeProcess(c.c_void_p(ph)) == 0
        assert _winapi.WaitForSingleObject(ph, 30000) == 0
        return _winapi.GetExitCodeProcess(ph)
    finally:
        k.TerminateJobObject(job, 1)
        accounting = (c.c_uint * 12)()
        for _ in range(100):
            assert k.QueryInformationJobObject(job, 1, accounting, c.sizeof(accounting), None)
            if not accounting[10]:  # ActiveProcesses
                break
            time.sleep(.02)
        assert not accounting[10]
        k.CloseHandle(job)
        time.sleep(.5)  # let Windows release the terminated game image mappings
        _winapi.CloseHandle(th)
        _winapi.CloseHandle(ph)


def check(a, home):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('SWAT4ONLINE_')}
    env.update(SWAT4ONLINE_HOME=str(home), SWAT4ONLINE_TESTMODE='1', USERPROFILE=str(home),
               APPDATA=str(home/'roaming'), LOCALAPPDATA=str(home/'local'), TEMP=str(home), TMP=str(home))
    version = sp.check_output([a.exe, '--version'], env=env, text=True, timeout=5).strip()
    cmd = [a.exe, '--' + a.edition, '--no-update']
    cmd += (['--host-lan', 'coop', 'FoodWall', '0', '900', '5', '1'] if a.role == 'host'
            else ['--join-lan', '127.0.0.1:53217'])
    dll = home/'cache/swat4online.dll'
    stamp = dll.parent/'.swat4online-cache'
    log = home/'logs/mod.log'
    assert launch(cmd, env) == 0 and digest(dll) == digest(a.current)
    assert b'__mod__\\swat4online.dll|' in stamp.read_bytes()
    before = digest(stamp)
    log.unlink()
    shutil.copyfile(a.old, dll)
    assert digest(dll) != digest(a.current)
    print(version, a.edition, a.role, a.case, 'launcher', digest(a.exe), 'stamp', before, 'stale', digest(dll))
    if a.case == 'fallback':
        fb = dll.parent/'fallback'
        fb.mkdir()
        shutil.copyfile(a.old, fb/dll.name)
        (fb/'plan.txt').write_text('version 99.0.0\nfile __mod__\\swat4online.dll swat4online.dll '
                                   f'{digest(a.old)} {a.old.stat().st_size}\n')
    if a.case == 'redirect':
        env.update(SWAT4ONLINE_FALLBACK='1', SWAT4ONLINE_DAT=str(a.exe.with_suffix('.bin')))
    if a.case == 'locked':
        with dll.open('rb'):
            rc = launch(cmd, env)
    else:
        rc = launch(cmd, env)
    print('exit', rc, 'cache', digest(dll), log.read_text(errors='replace').splitlines()[:1] if log.exists() else [])
    assert digest(stamp) == before and not (home/'logs/update.log').exists()
    if a.case in ('redirect', 'locked'):
        assert rc == 1 and not log.exists()
    else:
        assert rc == 0 and digest(dll) == digest(a.current)
        assert f'swat4-online {version} geladen' in log.read_text(errors='replace')


if __name__ == '__main__':
    if not __debug__ or c.sizeof(c.c_void_p) != 8:
        raise SystemExit('Use 64-bit Python with assertions enabled')
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('exe', 'current', 'old'):
        parser.add_argument(key, type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument('edition', choices=['original', 'tss'])
    parser.add_argument('role', choices=['host', 'join'])
    parser.add_argument('case', choices=['repair', 'locked', 'fallback', 'redirect'])
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=os.environ['TEMP']) as directory:
        check(args, Path(directory))
