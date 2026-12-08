#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# R455b: 精确补缺 blob（GET 探测 404 才 POST）→ tree → commit → force main
import json
import ssl
import subprocess
import urllib.request
import urllib.error

ctx = ssl.create_default_context()
ctx.check_hostname = False
ctx.verify_mode = ssl.CERT_NONE
op = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                 urllib.request.HTTPSHandler(context=ctx))
tok = open("D:/output/rkgame-1to1/build/.gh_token").read().strip()
H = {"Authorization": "token " + tok, "Accept": "application/vnd.github+json",
     "Content-Type": "application/json", "User-Agent": "rk"}


def call(method, path, body=None):
    d = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(
        "https://api.github.com/repos/Lieguch/cubegm-build-monkey" + path,
        data=d, method=method, headers=H)
    r = op.open(req, timeout=90)
    return json.loads(r.read() or b"{}")


def head_status(path):
    req = urllib.request.Request(
        "https://api.github.com/repos/Lieguch/cubegm-build-monkey" + path,
        method="GET", headers=H)
    try:
        op.open(req, timeout=60)
        return 200
    except urllib.error.HTTPError as e:
        return e.code


ls = subprocess.check_output(["git", "ls-tree", "-r", "HEAD"],
                             cwd="D:/output/rkgame-1to1").decode().splitlines()
ALLOW = ("src/", ".github/", "tools/", "decompiled/",
         "golden/sdcard_min/cores/", "golden/factory.")
EXACT = (".gitignore", "Makefile", "makefile", "README.md")
items = []
need = []
seen = set()
for line in ls:
    meta, path = line.split("\t", 1)
    mode, typ, sha = meta.split()
    if typ == "blob" and (path.startswith(ALLOW) or path in EXACT):
        items.append({"path": path, "mode": mode, "type": "blob", "sha": sha})
        if sha not in seen:
            seen.add(sha)
            need.append(sha)
print("tree items:", len(items), "unique blobs:", len(need))

missing = []
for i, sha in enumerate(need):
    if i % 100 == 0:
        print("probe %d/%d" % (i, len(need)))
    if head_status("/git/blobs/" + sha) != 200:
        missing.append(sha)
print("missing:", len(missing))

for i, sha in enumerate(missing):
    if i % 50 == 0:
        print("upload %d/%d" % (i, len(missing)))
    content = subprocess.check_output(["git", "cat-file", "blob", sha],
                                      cwd="D:/output/rkgame-1to1")
    import base64
    r = call("POST", "/git/blobs", {"content": base64.b64encode(content).decode("ascii"),
                                    "encoding": "base64"})
    assert r["sha"] == sha, (sha, r["sha"])
print("uploaded:", len(missing))

tr = call("POST", "/git/trees", {"tree": items})
print("tree =", tr["sha"])
base = call("GET", "/git/ref/heads/main")["object"]["sha"]
cm = call("POST", "/git/commits", {
    "message": "R455: code-only tree (remove non-code files & leaked-credential history from main; work log on CNB)",
    "tree": tr["sha"], "parents": [base]})
print("commit =", cm["sha"])
rf = call("PATCH", "/git/refs/heads/main", {"sha": cm["sha"], "force": True})
print("main ->", rf["object"]["sha"])
print("DONE")
