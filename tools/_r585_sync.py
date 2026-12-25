#!/usr/bin/env python3
# R585: 把本地工作树（git 跟踪 + 未跟踪的源码）同步到 InstaBox，仅上传 sha 不同的文件
import base64, hashlib, json, os, subprocess, sys, urllib.request

KEY = open(os.path.expanduser('~/.config/instabox/key')).read().strip()
API = 'https://api.instabox.sh'
M = 'm_agqychrdvyurnyynpkspkaam6q'
REMOTE_ROOT = '/data/home/rkgame'

def run(cmd, t=180):
    body = json.dumps({'cmd': cmd, 'timeoutSeconds': t}).encode()
    req = urllib.request.Request(API + '/v1/machines/' + M + '/exec', data=body, method='POST',
                                 headers={'X-API-Key': KEY, 'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=t + 60) as r:
        return json.loads(r.read().decode())

def put(local, remote, chunk=18000):
    raw = open(local, 'rb').read().replace(b'\r\n', b'\n')
    sha = hashlib.sha256(raw).hexdigest()
    b64 = base64.b64encode(raw).decode()
    tmp = remote + '.b64tmp'
    run(f'rm -f {tmp} {remote}.tmp')
    for i in range(0, len(b64), chunk):
        part = b64[i:i + chunk]
        d = run(f"printf '%s' '{part}' >> {tmp}", 60)
        if d.get('exitCode') not in (0, None):
            raise SystemExit(f'chunk upload failed for {remote}')
    cmd = (f"python3 -c \"import base64;open('{remote}.tmp','wb').write("
           f"base64.b64decode(open('{tmp}').read()))\" && mv {remote}.tmp {remote} && rm -f {tmp} && "
           f"sha256sum {remote} | cut -d' ' -f1")
    d = run(cmd, 60)
    got = (d.get('stdout') or '').strip().splitlines()
    ok = got and got[-1].strip() == sha
    print(('OK  ' if ok else 'ERR ') + f"{os.path.basename(local)} {sha[:12]} ({len(raw)} B)")
    if not ok:
        raise SystemExit(f'sha mismatch {remote}: {got}')

def main(listfile):
    files = [l.strip() for l in open(listfile) if l.strip() and 'MISSING:' not in l and '__pycache__' not in l]
    print(f'uploading {len(files)} files')
    for f in files:
        if not os.path.exists(f):
            print('SKIP missing local', f); continue
        if os.path.getsize(f) > 400000:
            print('SKIP big', f); continue
        put(f, f'{REMOTE_ROOT}/{f}')

if __name__ == '__main__':
    main(sys.argv[1])
