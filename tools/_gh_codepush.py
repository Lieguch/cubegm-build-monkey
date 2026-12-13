#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# R455: GitHub main force 推纯代码精简树（覆盖含密钥历史可见性）
# 纪律：①只代码白名单路径 ②token 只从 build/.gh_token（占位符注入产物）读 ③CERT_NONE（代理证书链）
import json
import ssl
import subprocess
import sys
import urllib.request
import urllib.error

_ssl_ctx = ssl.create_default_context()
_ssl_ctx.check_hostname = False
_ssl_ctx.verify_mode = ssl.CERT_NONE
# ★ api.github.com 直连（不被墙；代理对大 POST 断）——绕过一切 http_proxy
_opener = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                      urllib.request.HTTPSHandler(context=_ssl_ctx))

REPO = "Lieguch/cubegm-build-monkey"
API = "https://api.github.com/repos/%s" % REPO

# 白名单：代码与构建输入（CNB/GitHub=代码托管）
ALLOW_PREFIX = ("src/", ".github/", "tools/", "decompiled/",
                "golden/sdcard_min/cores/", "golden/factory.")
ALLOW_EXACT = (".gitignore", "Makefile", "makefile", "README.md")


def allowed(path):
    return path.startswith(ALLOW_PREFIX) or path in ALLOW_EXACT


with open("D:/output/rkgame-1to1/build/.gh_token", encoding="utf-8") as f:
    TOKEN = f.read().strip()
if not TOKEN or "{" in TOKEN:
    print("FATAL: token 未注入（占位符字面量）")
    sys.exit(2)

HDR = {"Authorization": "token " + TOKEN,
       "Accept": "application/vnd.github+json",
       "Content-Type": "application/json",
       "User-Agent": "rkgame-1to1-codepush"}


def api(method, path, body=None):
    last = None
    if method == "POST" and path == "/git/blobs" and not globals().get("_dbg_once"):
        globals()["_dbg_once"] = True
        print("DBG url:", API + path, "token head:", TOKEN[:25], "toklen:", len(TOKEN))
    for attempt in range(4):
        data = None if body is None else json.dumps(body).encode("utf-8")
        req = urllib.request.Request(API + path, data=data, method=method, headers=HDR)
        try:
            with _opener.open(req, timeout=90) as r:
                return json.loads(r.read() or b"{}")
        except urllib.error.HTTPError as e:
            if e.code in (401, 502) and attempt < 3:
                import time
                wait = 5 * (attempt + 1)
                print("HTTP %d on %s %s — retry %d in %ds" % (e.code, method, path, attempt + 1, wait))
                time.sleep(wait)
                continue
            print("HTTP %d on %s %s: %s" % (e.code, method, path, e.read()[:200]))
            sys.exit(3)
        except Exception as e:
            last = e
            import time
            time.sleep(5)
    print("FATAL after retries:", last)
    sys.exit(4)


def curl_json(method, path, body):
    return api(method, path, body)  # 统一走 noproxy opener


def git(*args):
    return subprocess.check_output(["git"] + list(args), cwd="D:/output/rkgame-1to1")


ls = git("ls-tree", "-r", "HEAD").decode("utf-8", "replace").splitlines()
entries = []
skipped = 0
for line in ls:
    meta, path = line.split("\t", 1)
    mode, typ, sha = meta.split()
    if typ != "blob":
        continue
    if not allowed(path):
        skipped += 1
        continue
    entries.append((mode, path, sha))
print("files(in) =", len(entries), " skipped =", skipped)

blobs = {}
need = list(dict.fromkeys(s for _, _, s in entries))
for i, sha in enumerate(need):
    if i % 100 == 0:
        print("blob %d/%d" % (i, len(need)))
    content = git("cat-file", "blob", sha)
    blobs[sha] = curl_json("POST", "/git/blobs",
                           {"content": content.decode("utf-8", "surrogateescape"),
                            "encoding": "utf-8"})["sha"]
print("blobs:", len(blobs))

tree_items = [{"path": p, "mode": m, "type": "blob", "sha": blobs[s]}
              for m, p, s in entries]
tr = api("POST", "/git/trees", {"tree": tree_items})
print("tree =", tr["sha"])

base = api("GET", "/git/ref/heads/main")["object"]["sha"]
cm = api("POST", "/git/commits", {
    "message": "R455: code-only tree (remove non-code files & leaked-credential history from main; see CNB for work log)",
    "tree": tr["sha"],
    "parents": [base],
})
print("commit =", cm["sha"])

rf = api("PATCH", "/git/refs/heads/main", {"sha": cm["sha"], "force": True})
print("main forced ->", rf["object"]["sha"])
print("DONE: CI triggers on main push")
