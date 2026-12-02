# -*- coding: utf-8 -*-
"""dispatch diag-build 并轮询最新 run 状态"""
import urllib.request, urllib.error, json, ssl, sys, time

TOK = open('.pat').read().strip()
CTX = ssl._create_unverified_context()
REPO = 'Lieguch/cubegm-build-monkey'
HDR = {'Accept': 'application/vnd.github+json', 'User-Agent': '1to1-push',
       'Authorization': 'Bearer ' + TOK}

def api(url, data=None, method=None):
    req = urllib.request.Request(url, data=data, method=method,
                                 headers=dict(HDR, **{'Content-Type': 'application/json'} if data else {}))
    return urllib.request.urlopen(req, context=CTX)

mode = sys.argv[1] if len(sys.argv) > 1 else 'dispatch'

if mode == 'dispatch':
    url = f'https://api.github.com/repos/{REPO}/actions/workflows/diag-build.yml/dispatches'
    body = json.dumps({'ref': 'main'}).encode()
    try:
        r = api(url, data=body, method='POST')
        print('dispatch HTTP', r.status)
    except urllib.error.HTTPError as e:
        print('dispatch FAIL HTTP', e.code, e.read().decode()[:300]); sys.exit(1)

# 轮询最新 run
for i in range(80):
    time.sleep(20)
    d = json.load(api(f'https://api.github.com/repos/{REPO}/actions/workflows/diag-build.yml/runs?per_page=2'))
    runs = d.get('workflow_runs', [])
    if not runs:
        print(i, 'no runs yet'); continue
    run = runs[0]
    print(f"[{i}] run {run['id']} sha={run['head_sha'][:10]} {run['status']} {run['conclusion']} {run['created_at']}")
    if run['status'] == 'completed':
        # 列 job 明细
        jd = json.load(api(f"https://api.github.com/repos/{REPO}/actions/runs/{run['id']}/jobs"))
        for j in jd.get('jobs', []):
            print(f"  job {j['name']}: {j['conclusion']}")
            for s in j.get('steps', []):
                if s['conclusion'] not in ('success', 'skipped', None):
                    print(f"    [FAIL] {s['name']}: {s['conclusion']}")
        sys.exit(0 if run['conclusion'] == 'success' else 2)
sys.exit(3)
