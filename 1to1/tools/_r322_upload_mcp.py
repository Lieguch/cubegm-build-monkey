#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""R322: 通过 InstaBox MCP 原生 API 分块上传 upgrade ELF 到云开发。
   不用 ibx_gmail.sh（已证实 12m 无输出挂死）。"""
import base64, hashlib, os, sys, time

TOKEN = open(r"D:/output/rkgame-1to1/.pat", encoding="utf-8").read().strip()
SRC = r"D:/output/rkgame-1to1/_sdcard_drop/latest_upgrade/rkgame.rebuilt.elf"
DST = "/data/workspace/m15_verify/build/rkgame.upgrade.elf"
CHUNK = 4 * 1024 * 1024

def api(method, url, payload=None, stream=False):
    import urllib.request, ssl, json
    data = json.dumps(payload).encode() if payload else None
    req = urllib.request.Request(url, data=data, method=method, headers={
        "Authorization": "Bearer " + TOKEN,
        "Accept": "application/json", "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=180, context=ssl._create_unverified_context()) as r:
        if stream:
            return r
        return json.loads(r.read().decode())

def wait_machine(machines):
    for m in machines:
        if m["status"] == "running":
            return m
    # 有 pending 则等待
    pend = [m for m in machines if m["status"] == "pending"]
    if pend:
        print("waiting machine:", pend[0]["id"], pend[0]["name"])
        return None
    return machines[0] if machines else None

machines = api("GET", "https://instabox.meta-api.io/api/v1/machines")
m = wait_machine(machines)
while not m:
    time.sleep(20); machines = api("GET", "https://instabox.meta-api.io/api/v1/machines"); m = wait_machine(machines)
print("machine:", m["id"], m["name"], m["status"])

# 取现有 sha（新建则空）
try:
    getr = api("GET", f"https://instabox.meta-api.io/api/v1/files/{DST}")
    remote_sha = getr.get("sha256", "")
    if remote_sha:
        print("skip: file exists sha=", remote_sha[:12]); sys.exit(0)
except Exception as e:
    remote_sha = None

content = open(SRC, "rb").read()
file_sha = hashlib.sha256(content).hexdigest()
print("src sha256:", file_sha[:12], os.path.getsize(SRC), "B")

# 建上传任务
t = api("POST", f"https://instabox.meta-api.io/api/v1/files/{DST}/uploads", {"operation": "upload", "size": len(content)})
upload_id = t["uploadId"]
print("upload id:", upload_id)

uploaded = 0
with open(SRC, "rb") as f:
    idx = 0
    while True:
        chunk = f.read(CHUNK)
        if not chunk:
            break
        # 块内再分 256KB 小包发，防单个大 HTTP 挂死
        off = 0
        while off < len(chunk):
            part = chunk[off:off+262144]
            off += len(part)
            body = {"content": base64.b64encode(part).decode(),
                    "partNumber": idx + 1, "uploadId": upload_id}
            api("POST", f"https://instabox.meta-api.io/api/v1/files/{DST}/parts", body)
            idx += 1
            sys.stdout.write("."); sys.stdout.flush()
        uploaded += len(chunk)
print(f"\nchunks sent")

api("POST", f"https://instabox.meta-api.io/api/v1/files/{DST}/complete",
    {"uploadId": upload_id,
     "parts": [b64.encode() if False else {"partNumber": i} for i in range(1, idx+1)]})

# 回读校验
g = api("GET", f"https://instabox.meta-api.io/api/v1/files/{DST}")
g_sha = g.get("sha256", "")
print("remote sha256:", g_sha[:12])
assert g_sha == file_sha, "SHA MISMATCH"
print("OK")
