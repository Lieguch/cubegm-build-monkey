#!/usr/bin/env python3
# R585: 分片下行 InstaBox 构建产物（远端先 gzip 打包，再 24KB 分片 base64 拉取）
import base64, hashlib, json, os, subprocess, sys, glob, time

HOME = os.path.expanduser('~')
KEY = open(os.path.join(HOME, '.config', 'instabox', 'key')).read().strip()
API = 'https://api.instabox.sh'
M = 'm_agqychrdvyurnyynpkspkaam6q'

def run(cmd, timeout=120):
    body = json.dumps({'cmd': cmd, 'timeoutSeconds': timeout}).encode()
    import urllib.request
    req = urllib.request.Request(API + '/v1/machines/' + M + '/exec', data=body, method='POST',
                                 headers={'X-API-Key': KEY, 'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=timeout + 60) as r:
        return json.loads(r.read().decode())

def sh(cmd, timeout=120):
    d = run(cmd, timeout)
    return (d.get('stdout') or ''), (d.get('stderr') or ''), d.get('exitCode')

def _get_chunk(remote, chunk, i, retries=10):
    import base64, time
    for att in range(retries):
        out, err, rc = sh(f'dd if={remote} bs={chunk} skip={i} count=1 2>/dev/null | base64 -w0')
        s = ''.join(out.split())
        if len(s) > 100:
            try:
                return base64.b64decode(s)
            except Exception:
                pass
        time.sleep(0.4)
    raise SystemExit(f'chunk {i} failed')

def download(remote, local, chunk=24000, workers=1):
    import concurrent.futures
    out, err, rc = sh(f'stat -c %s {remote}')
    size = int(out.strip().splitlines()[0])
    n = (size + chunk - 1) // chunk
    print(f"{remote}: {size} B -> {n} chunks, workers={workers}", flush=True)
    parts = [None] * n
    done = [0]
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = {ex.submit(_get_chunk, remote, chunk, i): i for i in range(n)}
        for f in concurrent.futures.as_completed(futs):
            parts[futs[f]] = f.result()
            done[0] += 1
            if done[0] % 40 == 0:
                print(f"  {done[0]}/{n}", flush=True)
    buf = b''.join(parts)
    data = bytes(buf)
    print(f"  got {len(data)} B sha256={hashlib.sha256(data).hexdigest()[:16]}", flush=True)
    open(local + '.tmp', 'wb').write(data)
    os.replace(local + '.tmp', local)
    return hashlib.sha256(data).hexdigest()

def _unused():
    buf = bytearray()
    for i in range(0):
        for att in range(5):
            out, err, rc = sh(f'dd if={remote} bs={chunk} skip={i} count=1 2>/dev/null | base64 -w0')
            s = ''.join(out.split())
            if len(s) > 100:
                try:
                    buf.extend(base64.b64decode(s))
                    break
                except Exception:
                    pass
            time.sleep(0.5)
        else:
            raise SystemExit(f'chunk {i} failed')
        if i % 25 == 0:
            print(f"  chunk {i}/{n} ({len(buf)} B)", flush=True)
    data = bytes(buf)
    print(f"  got {len(data)} B sha256={hashlib.sha256(data).hexdigest()[:16]}", flush=True)
    open(local + '.tmp', 'wb').write(data)
    os.replace(local + '.tmp', local)
    return hashlib.sha256(data).hexdigest()

if __name__ == '__main__':
    remote_tar, local_tar = sys.argv[1], sys.argv[2]
    exp = sys.argv[3] if len(sys.argv) > 3 else None
    h = download(remote_tar, local_tar)
    if exp and not h.startswith(exp):
        print('SHA MISMATCH', h, exp); raise SystemExit(2)
    print('OK')
