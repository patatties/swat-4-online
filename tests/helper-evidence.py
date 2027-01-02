"""Offline only: helper-test.exe plus path to offline swat-channel/channel.py."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(sys.argv[2]).resolve().parent))
import channel as ephemeral

exe = Path(sys.argv[1]).resolve(strict=True)
pair = ephemeral.make_pair()
leaf = 'a' * 64
role = 'helper TwoFly:TF-SWAT-H1 public ' + leaf


def evidence(serial, version='0.9.0', helper=role, digest='b'*64, fault=''):
    text = f'version {version}\nlauncher {version} {digest} 123 TwoFly.exe\n{helper}\n'
    manifest = text.encode()
    assets = [dict(name='TwoFly.exe', size=123, sha256=digest),
              dict(name='twofly-manifest.txt', size=len(manifest), sha256=hashlib.sha256(manifest).hexdigest())]
    row = dict(version=version, tag='v'+version, time='t', notes='fixture', assets=assets)
    history = dict(version="0.7.2", tag="v0.7.2", notes="old", time="t")
    tf = dict(latest=version, releases=[row,history], checked='t', more=False)
    if fault == 'rows': tf['releases'].append(row)
    if fault == 'asset': assets.append(assets[0])
    if fault == 'friends': assets[0]['name'] = 'TwoFly-friends.exe'
    if fault == 'launcher': assets[0]['size'] += 1
    body = json.dumps(dict(format=1, repos=dict(twofly=tf), serial=serial, time='t'),
                      sort_keys=True, separators=(',', ':')).encode()
    if fault == 'duplicate': body = body.replace(b'"format":1', b'"format":1,"format":1')
    return ephemeral.sign(body, pair), manifest


with tempfile.TemporaryDirectory() as tmp:
    home = Path(tmp)
    base = home/'helper-v1'
    incoming = base/'incoming'
    incoming.mkdir(parents=True)
    pub = home/'pub'
    pub.write_text(ephemeral.public_of(pair))
    def run(label, proofs, ok=False):
        for name, data in zip(['list.json', 'twofly-manifest.txt'], proofs):
            file = incoming/name
            if data is None: file.unlink(missing_ok=True)
            else: file.write_bytes(data)
        rc = subprocess.run([exe, 'evidence'], cwd=home, timeout=10).returncode
        if rc != (0 if ok else 7): raise AssertionError((label,rc))
        print(label, 'approved evidence' if ok else 'denied', flush=True)

    a = evidence(40)
    run('absent', (None, None))
    run('signature', (a[0][:-1]+b'!', a[1]))
    run('first', a, True)
    pub.write_text(ephemeral.public_of(ephemeral.make_pair()))
    run('wrong signing key', a)
    pub.write_text(ephemeral.public_of(pair))
    run('replay', a, True)
    run('no cached trust', (None, a[1]))
    run('tampered manifest', (a[0], a[1]+b'!'))
    run('serial rollback', evidence(39))
    run('unchanged release', evidence(41), True)
    run('equal conflict', evidence(41,'0.9.1'))
    run('same version replacement', evidence(42,digest='c'*64))
    run('lower version', evidence(43,'0.8.9'))
    run('old after newer rejection', a)
    run('new valid', evidence(44,'0.9.1'), True)
    b = evidence(45,'0.9.2')
    run('missing newer manifest', (b[0],None))
    run('prior after missing', evidence(44,'0.9.1'))
    run('complete retry', b, True)
    withdrawal = evidence(46,'0.9.2',helper='')
    run('revoked', withdrawal)
    run('prior after revoked', b)
    run('same release after revocation', evidence(47,'0.9.2'))
    for i, fault in enumerate(['rows','asset','friends','launcher','duplicate']):
        run(fault, evidence(50+i,'0.10.'+str(i),fault=fault))
    run('wrong role',evidence(60,'0.11.0',role.replace('public','friends')))
    run('two roles',evidence(61,'0.11.1',role+'\n'+role))
    c = evidence(62,'0.12.0')
    run('fresh higher release',c,True)
    interrupted = base/'floor/state.new'
    interrupted.write_bytes(b'partial')
    run('interrupted floor write', c)
    interrupted.unlink()
    (base/'floor/state').write_bytes(b'broken')
    run('corrupt floor',c)
    (base/'floor/state').unlink()
    run('missing floor',c)
# Each call launches a new process. No fault is injected on replay.
for mode in ['write','partial','flush','create','replace','marker-create','marker-write',
             'marker-flush','marker-clear','success']:
    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp)
        floor = home/'helper-v1/floor'
        incoming = home/'helper-v1/incoming'
        incoming.mkdir(parents=True)
        (home/'pub').write_text(ephemeral.public_of(pair))
        def attempt(proofs, fault=None):
            for name, data in zip(['list.json','twofly-manifest.txt'], proofs):
                (incoming/name).write_bytes(data)
            cmd = [exe,'evidence'] + ([fault] if fault else [])
            return subprocess.run(cmd,cwd=home,timeout=10).returncode
        assert attempt(b) == 0
        before = (floor/'state').read_bytes()
        rc = attempt(withdrawal, None if mode=='success' else mode)
        replay = attempt(b)
        blocked = ((floor/'pending').exists() or (floor/'state.new').exists() or (floor/'lock').stat().st_size != 0)
        print(mode,'denial',rc,'replay',replay,'blocked',blocked,flush=True)
        assert rc == replay == 7 and blocked == (mode!='success')
        if mode not in ('marker-clear','success'): assert (floor/'state').read_bytes()==before
        if mode in ('write','partial','flush','replace'): assert (floor/'state.new').exists()
        if mode!='success': assert attempt(c)==7
