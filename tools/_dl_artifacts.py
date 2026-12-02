# -*- coding: utf-8 -*-
"""下载指定 run 的全部 artifact 到 _dl/<run_id>/"""
import urllib.request, json, ssl, sys, zipfile, os
TOK = open('.pat').read().strip()
CTX = ssl._create_unverified_context()
REPO = 'Lieguch/cubegm-build-monkey'
HDR = {'Accept': 'application/vnd.github+json', 'User-Agent': 'x', 'Authorization': 'Bearer ' + TOK}
run_id = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else f'_dl/{run_id}'
os.makedirs(out, exist_ok=True)
d = json.load(urllib.request.urlopen(urllib.request.Request(
    f'https://api.github.com/repos/{REPO}/actions/runs/{run_id}/artifacts', headers=HDR), context=CTX))
for a in d.get('artifacts', []):
    url = a['archive_download_url']
    # 302 到 SAS URL；不能带 Authorization
    req = urllib.request.Request(url, headers=HDR)
    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *a, **k): return None
    # ★ R340：opener 必须显式带免校验 CTX（默认上下文走严格 CA 校验，
    #   本机对 api.github.com 证书报 CERTIFICATE_VERIFY_FAILED: Missing SKI）
    op = urllib.request.build_opener(urllib.request.HTTPSHandler(context=CTX), NoRedirect)
    try:
        op.open(req)
        print('no redirect?'); continue
    except urllib.error.HTTPError as e:
        if e.code not in (302, 301, 307):
            print(a['name'], 'ERR', e.code); continue
        loc = e.headers['Location']
    data = urllib.request.urlopen(urllib.request.Request(loc, headers={'User-Agent': 'x'}), context=CTX).read()
    p = os.path.join(out, a['name'] + '.zip')
    open(p, 'wb').write(data)
    print(a['name'], len(data), 'B saved ->', p)
