# -*- coding: utf-8 -*-
"""查最近 diag-build runs 状态（非触发，只读）"""
import json, ssl, urllib.request
TOK = open('.pat').read().strip()
CTX = ssl._create_unverified_context()
REPO = 'Lieguch/cubegm-build-monkey'
HDR = {'Accept': 'application/vnd.github+json', 'User-Agent': '1to1-push', 'Authorization': 'Bearer ' + TOK}
url = f'https://api.github.com/repos/{REPO}/actions/workflows/diag-build.yml/runs?per_page=5'
d = json.load(urllib.request.urlopen(urllib.request.Request(url, headers=HDR), context=CTX))
for run in d.get('workflow_runs', []):
    print(f"run {run['id']}  {run['head_sha'][:10]}  {run['status']:10s} {run['conclusion'] or '-'}  {run['created_at']}  event={run['event']}")
