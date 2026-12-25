#!/usr/bin/env python3
# R585 InstaBox 工具：分片上传 + sha256 校验 + 远程命令执行（Python 直接走 REST，避开本地 shell 转义）
import base64, hashlib, json, os, sys, urllib.request

HOME = os.path.expanduser('~')
KEY = open(os.path.join(HOME, '.config', 'instabox', 'key')).read().strip()
API = 'https://api.instabox.sh'
M = 'm_agqychrdvyurnyynpkspkaam6q'

def run(cmd, timeout=120):
    body = json.dumps({'cmd': cmd, 'timeoutSeconds': timeout}).encode()
    req = urllib.request.Request(API + '/v1/machines/' + M + '/exec', data=body, method='POST',
                                 headers={'X-API-Key': KEY, 'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=timeout + 60) as r:
        d = json.loads(r.read().decode())
    return d

def put(local, remote):
    raw = open(local, 'rb').read()
    # 统一 LF（远端是 Linux）
    raw = raw.replace(b'\r\n', b'\n')
    b64 = base64.b64encode(raw).decode()
    sha = hashlib.sha256(raw).hexdigest()
    tmp = remote + '.b64tmp'
    run(f'rm -f {tmp} {remote}.tmp')
    step = 24000
    for i in range(0, len(b64), step):
        part = b64[i:i + step]
        d = run(f"printf '%s' '{part}' >> {tmp}", 60)
        if d.get('exitCode') not in (0, None):
            raise RuntimeError(f'chunk upload failed: {d}')
    cmd = f"python3 -c \"import base64,sys;open('{remote}.tmp','wb').write(base64.b64decode(open('{tmp}').read()))\" && mv {remote}.tmp {remote} && rm -f {tmp} && sha256sum {remote} | cut -d' ' -f1"
    d = run(cmd, 60)
    got = (d.get('stdout') or '').strip().splitlines()
    got_sha = got[-1].strip() if got else ''
    ok = (got_sha == sha)
    print(f"{'OK ' if ok else 'ERR'} put {os.path.basename(local)} -> {remote} sha={got_sha[:16]} (want {sha[:16]}) size={len(raw)}")
    if not ok:
        raise SystemExit(2)

if __name__ == '__main__':
    if sys.argv[1] == 'put':
        put(sys.argv[2], sys.argv[3])
    elif sys.argv[1] == 'sh':
        t = int(sys.argv[3]) if len(sys.argv) >= 4 else 120
        cmd = sys.argv[2]
        d = run(cmd, t)
        out = (d.get('stdout') or '')
        err = (d.get('stderr') or '')
        print(out, end='' if out.endswith('\n') else '\n')
        if err:
            print('[stderr]', err[:4000])
        print(f"[exit={d.get('exitCode')} timedOut={d.get('timedOut')}]")
