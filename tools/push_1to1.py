"""推送 rkgame 1:1 重构地基到 GitHub（Git Data API）。
铁律：blob 格式 {"content": b64, "encoding":"base64"}；推送后逐 blob SHA1 校验。
"""
import urllib.request, urllib.error, json, base64, hashlib, os, ssl, sys

REPO = "Lieguch/cubegm-build-monkey"
CTX = ssl._create_unverified_context()
LOCAL = r"D:/output/rkgame-1to1"
import os as _os
# Token 不入库：优先环境变量 GITHUB_TOKEN，其次本地密钥文件 .pat（不在推送范围）
_PAT_FILE = _os.path.join(LOCAL, ".pat")
TOK = _os.environ.get("GITHUB_TOKEN") or (
    open(_PAT_FILE, encoding="utf-8").read().strip() if _os.path.exists(_PAT_FILE) else "")
if not TOK:
    raise SystemExit("missing GitHub PAT: set GITHUB_TOKEN or create .pat")

# ★★ 2026-10-03（第 121 轮，判据 FILELIST-TOOLCHAIN.md F1）：清单规则**移出本文件**。
#   病灶（结构性）：本脚本因 `EXCLUDE={'tools/push_1to1.py'}`（自身含 token）**永不入库**
#   ⇒ `sync_mirror.py` 复用本脚本取清单，在**云工作区必然失败**
#   （实测 `can't open file .../push_1to1.py`）⇒ 循环依赖。
#   根治：规则抽到 `tools/filelist.py`（**不含 token** ⇒ 可入库可上云），
#        本文件与 `sync_mirror.py` **共同 import**它⇒ 规则仍只写一处、不会漂移。
#   F1 把关：抽出后 `--list-only` 输出与抽出前**逐行相同**（881/653）。
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from filelist import FILES, MODE755, is_build_artifact, _token_hits  # noqa: E402


if _token_hits:
    print('[skip] 含 token 未推送: %s' % ', '.join(_token_hits))

# ★ `--list-only`（2026-09-23）：只打印"会推送哪些文件"，不做任何网络操作。
#   用途：把同一份清单复用到其它镜像目标（CNB / AC Git），避免"再写一遍挑选规则"导致漂移。
#   跳过规则与 `upload_one()` 共用 `is_build_artifact`（同一份规则，防漂移）。
if '--list-only' in sys.argv:
    _skip = is_build_artifact
    _keep = [(a, b) for a, b in FILES if not _skip(a)]
    print("FILELIST\t%d\t(跳过构建产物/备份 %d)" % (len(_keep), len(FILES) - len(_keep)))
    for _a, _b in sorted(_keep, key=lambda x: x[1]):
        print("%s\t%s" % (_a, _b))
    raise SystemExit(0)


def gh(method, path, body=None, tries=8):
    import time as _time
    url = "https://api.github.com/repos/%s/%s" % (REPO, path)
    h = {"Accept": "application/vnd.github+json", "User-Agent": "1to1-push",
         "Authorization": "Bearer " + TOK}
    data = None
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        h["Content-Type"] = "application/json"
    for attempt in range(tries):
        req = urllib.request.Request(url, data=data, headers=h, method=method)
        try:
            with urllib.request.urlopen(req, timeout=90, context=CTX) as r:
                raw = r.read()
                _time.sleep(0.12)
                return json.loads(raw) if raw else {}
        except urllib.error.HTTPError as e:
            err = e.read().decode("utf-8", "replace")
            if e.code in (403, 429, 422, 500, 502, 503, 504) and attempt < tries - 1:
                wait = 20 * (attempt + 1)
                print("HTTP %d %s %s -> wait %ds (retry %d/%d)" % (e.code, method, path, wait, attempt + 1, tries - 1), flush=True)
                _time.sleep(wait)
                continue
            print("HTTP %d %s %s\n%s" % (e.code, method, path, err[:700]))
            sys.exit(1)
        except Exception as e:
            # socket 超时 / 连接被重置等 —— 原先未捕获 ⇒ 表现为**静默挂死**（日志停在某个 blob）
            if attempt < tries - 1:
                wait = min(5 * (attempt + 1), 30)
                print("NET  retry %d/%d in %ds: %s" % (attempt + 1, tries - 1, wait, e), flush=True)
                _time.sleep(wait)
                continue
            print("NET  请求失败: %s" % e)
            sys.exit(1)


ref = gh("GET", "git/refs/heads/main")
BASE = ref["object"]["sha"]
print("remote main =", BASE[:12])
base_tree = gh("GET", "git/commits/" + BASE)["tree"]["sha"]

tree_items = []
local_shas = {}
missing = [rel for rel, _ in FILES if not os.path.exists(os.path.join(LOCAL, rel))]
if missing:
    # 硬门禁：清单里列出的文件必须存在，禁止静默跳过（曾因此漏推 abi_check.py）
    print("FATAL 清单文件缺失，拒绝推送：")
    for m in missing:
        print("   ", m)
    sys.exit(3)
print("files to push: %d" % len(FILES))

# 增量推送：先读远端 tree；内容未变的文件不重传、也不进 tree 条目（由 base_tree 继承）。
# 此前每次重传全部 ~1143 个 blob：既慢（十几分钟），又让 git/trees payload 变大
# （曾被 GitHub 以 422 "input too large / timed out" 拒绝）。
# ---- 推送前门禁：workflow YAML 必须可解析 ------------------------------------
# ★★ 血泪：`name: \`.rodata\` ...` —— YAML 中**反引号不能作为标量开头**，
#   结果是整个 workflow **解析失败**：GitHub 用文件路径当 run 的 name、**不产生任何 job**，
#   表现为「该 workflow 莫名其妙 failure 且没有 steps」—— 排查时极易误判成脚本报错。
#   ⇒ 每次推送前对所有 .yml 做一次解析自检（有 pyyaml 就严格解析）。
def _validate_yaml():
    import re                    # ★ 本函数独立自足：避免依赖模块级 import（曾因未导入 re 直接 NameError 崩掉推送）
    import glob
    try:
        import yaml  # noqa
    except ImportError:
        yaml = None
    bad = []
    for f in glob.glob(os.path.join(LOCAL, ".github/workflows/*.yml")):
        txt = open(f, encoding="utf-8").read()
        if yaml is not None:
            try:
                yaml.safe_load(txt)
            except Exception as e:
                bad.append((f, str(e).splitlines()[0]))
        else:
            # 无 pyyaml 时的轻量检查：`- name:` / 键值行里以 YAML 保留字符开头
            for i, line in enumerate(txt.splitlines(), 1):
                m = re.match(r"^\s*[-\s]*name:\s*([`@%&*!\|>])", line)
                if m:
                    bad.append((f, "line %d: 标量以 %r 开头（YAML 保留字符）" % (i, m.group(1))))
    return bad


_bad_yaml = _validate_yaml()
if _bad_yaml:
    print("!! workflow YAML 解析失败，已中止推送：")
    for f, msg in _bad_yaml:
        print("   %s  %s" % (os.path.basename(f), msg))
    sys.exit(4)
print("workflow YAML 自检通过（%d 个文件）" % len(__import__("glob").glob(
    os.path.join(LOCAL, ".github/workflows/*.yml"))))

_rt = gh("GET", "git/trees/%s?recursive=1" % base_tree)
REMOTE_SHA = {t["path"]: t["sha"] for t in _rt.get("tree", []) if t["type"] == "blob"}
print("远端 blob 数 = %d（未变更的将跳过上传）" % len(REMOTE_SHA))
from concurrent.futures import ThreadPoolExecutor


def upload_one(item):
    rel, remote = item
    p = os.path.join(LOCAL, rel)
    # 卫生门禁：编译产物/缓存不入库
    # ★★★ 2026-09-21（GAP 16.56）：`XUnzip.o` **禁止入库**。
    #   历史（"同一根因三次复发"的完整链条）：
    #     ① 起初只在 .o 缺失时编译 ⇒ 改了 unzip.cpp 不生效；
    #     ② 改成 `-nt` 比时间戳 ⇒ git checkout 后两边 mtime 都等于 checkout 时刻，不可靠；
    #     ③ 改成"源码哈希缓存"，**并为 .o 开了"必须入库"的例外** ⇒ 记账哈希写成新源码的
    #        哈希、而仓库里的 .o 仍是旧源码产物 ⇒ 判定"无需重编"永远成立 ⇒
    #        **陈旧对象在仓库里被永久钉住**（实测：0.96 秒能编出 21/30 命中工厂的对象，
    #        而入库那个只有 11/30，且带 7 个 .debug_* 节、明显来自另一版源码）。
    #   ⇒ 正确做法：**构建产物一律不入库**；`link_audit.sh` 每次必重编（0.96 秒），
    #     编译失败即中止。入库 .o 只会制造"静默陈旧"。
    if is_build_artifact(rel):     # ★ 与 --list-only 共用同一份规则（防漂移）
        print("  [skip] %s（构建产物/备份）" % rel)
        return None
    data = open(p, "rb").read()
    # 防线：shell/汇编/链接脚本/yml 必须是 LF，否则 dash 报 "set: Illegal option -"
    if rel.endswith((".sh", ".yml", ".S", ".ld")) and b"\r\n" in data:
        data = data.replace(b"\r\n", b"\n")
        open(p, "wb").write(data)
        print("  [lf-fix] %s" % rel)
    loc = hashlib.sha1(b"blob %d\x00" % len(data) + data).hexdigest()
    if REMOTE_SHA.get(remote) == loc:
        return ("skip", rel, remote, loc, 0)
    blob = gh("POST", "git/blobs", {"content": base64.b64encode(data).decode("ascii"),
                                    "encoding": "base64"})
    if blob["sha"] != loc:
        raise SystemExit("BLOB MISMATCH %s api=%s local=%s" % (rel, blob["sha"], loc))
    return ("up", rel, remote, loc, blob["sha"], len(data))


up_cnt = 0
skip_cnt = 0
with ThreadPoolExecutor(max_workers=4) as ex:
    for r in ex.map(upload_one, FILES):
        if r is None:          # 跳过的构建产物（__pycache__/.pyc/.o）
            continue
        local_shas[r[2]] = r[3]
        if r[0] == "skip":
            skip_cnt += 1
            continue
        up_cnt += 1
        tree_items.append({"path": r[2],
                           "mode": "100755" if r[2] in MODE755 else "100644",
                           "type": "blob", "sha": r[4]})
        print("  blob %s  %-44s (%d B)" % (r[4][:10], r[2], r[5]))
print("增量推送：上传 %d / 跳过未变更 %d（tree 条目 %d）" % (up_cnt, skip_cnt, len(tree_items)))
# ★ 无变更时必须**早退**：此前仍然 POST 一个 `"tree": []` 的载荷，GitHub 直接回
#   422 Invalid tree info（实测，且重试 7 次都一样）。这不是可重试故障，是请求本身无效。
if not tree_items:
    print("无变更：远端 %s 已与本地一致（%d 个文件全部命中）" % (BASE[:12], len(FILES)))
    print("VERIFY %d/%d blobs match" % (len(FILES), len(FILES)))
    sys.exit(0)

tree = gh("POST", "git/trees", {"base_tree": base_tree, "tree": tree_items})
new_tree = tree["sha"]
commit = gh("POST", "git/commits", {
    "message": ("feat(1to1): rkgame 1:1 忠实重构地基 —— 差分验证门禁 + 源树确权 + 重建台账\n\n"
                "P1-A 差分验证工具链（已自检 golden-vs-golden = 100% T1，扰动可拦截）:\n"
                "  - tools/funcdump.py   objdump -d -> 逐函数归一化指令序列（消除布局差异）\n"
                "  - tools/funcdiff.py   函数级门禁 T1/T2/T3/FAIL，输出语义等价覆盖率\n"
                "  - golden/factory.funcs.json  原厂金标准（835 函数 / 715,473 指令）\n\n"
                "P1-B 源树还原 + 确权（41 个 STT_FILE 编译单元）:\n"
                "  - 上游开源 581 函数/194,454 B (61.3%)，专有 223 函数/122,922 B (38.7%)\n"
                "  - 更正：'zlib 1.2.5' 系误判（是 .rodata 数据表字节）；\n"
                "    XUnzip 桶实为 XZip(TUnzip)+miniunz+内嵌 zlib 1.1.x（huft_build/inflate_blocks 特征）\n"
                "  - ledger/functions.csv  223 个专有函数逐函数台账（含模块/尺寸/源文件）\n\n"
                "P2-A 版本指纹匹配工具（vermatch.py / stb_range.py）:\n"
                "  - stb_truetype 名称指纹在 v1.19~v1.26 全区间 81/81 覆盖\n"
                "    => 名称不足以定版，须同工具链编译后按函数尺寸/指令序列落定"),
    "tree": new_tree, "parents": [BASE]})
new_sha = commit["sha"]
print("new commit  =", new_sha)

up = gh("PATCH", "git/refs/heads/main", {"sha": new_sha, "force": False})
print("main now    =", up["object"]["sha"][:12])

# ---- 推送后校验：远端 tree 里每个 blob sha 必须等于本地 git blob SHA1 ----
vt = gh("GET", "git/trees/%s?recursive=1" % new_tree)
rm = {t["path"]: t["sha"] for t in vt.get("tree", []) if t["type"] == "blob"}
ok = bad = 0
for path, loc in local_shas.items():
    if rm.get(path) == loc:
        ok += 1
    else:
        bad += 1
        print("  MISMATCH %s remote=%s local=%s" % (path, rm.get(path), loc))
print("VERIFY %d/%d blobs match" % (ok, ok + bad))
sys.exit(0 if bad == 0 else 2)
