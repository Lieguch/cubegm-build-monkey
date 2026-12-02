# -*- coding: utf-8 -*-
"""lint_stack_alias.py 三向自测：正向 PASS / 两处退回归 FAIL / 还原 PASS。幂等。"""
import os, re, shutil, subprocess, sys
ROOT = r"D:\output\rkgame-1to1"
PY = r"C:\Users\Administrator\.workbuddy\binaries\python\envs\default\Scripts\python.exe"
GATE = os.path.join(ROOT, "tools", "lint_stack_alias.py")
RG = os.path.join(ROOT, "src", "proprietary", "core", "FUN_002b7510_run_game.c")
FP = os.path.join(ROOT, "src", "proprietary", "core", "FUN_00016f08_FilePreEmu.c")

def run():
    r = subprocess.run([PY, GATE], capture_output=True, text=True, encoding="utf-8")
    return r.returncode, r.stdout

def with_backup(path, mutate, label, expect_rc):
    bak = path + ".r340bak"
    shutil.copy2(path, bak)
    try:
        t = open(path, encoding="utf-8").read()
        t2 = mutate(t)
        assert t2 != t, f"{label}: 变换未生效"
        tmp = path + ".tmp"
        open(tmp, "w", encoding="utf-8", newline="").write(t2)
        os.replace(tmp, path)
        rc, out = run()
        ok = (rc == expect_rc)
        print(f"[{'OK' if ok else 'XX'}] {label}: rc={rc} (期望 {expect_rc})")
        for ln in out.splitlines():
            if "★" in ln or "FAIL" in ln or "PASS" in ln:
                print("      " + ln.strip())
        return ok
    finally:
        shutil.copy2(bak, path)
        os.remove(bak)

rc, out = run()
print(f"[{'OK' if rc == 0 else 'XX'}] 正向（修复态）: rc={rc} (期望 0)")
ok1 = rc == 0
for ln in out.splitlines():
    if "INFO" in ln or "PASS" in ln or "★" in ln:
        print("      " + ln.strip())

# 反向 1：run_game.c 退回归（恢复 acStack_154 声明 + strupr(acStack_154) + 0x800 分支偏移写）
def m1(t):
    t = t.replace("  char * const ze_name = (char *)&local_158 + 4;\n",
                  "  char * const ze_name = (char *)&local_158 + 4;\n  char acStack_154 [4];\n  char acStack_150 [288];\n")
    t = t.replace("strupr(ze_name);", "strupr(acStack_154);", 1)
    t = t.replace('builtin_strncpy((char *)&local_158 + sVar5 + 4,"e.cf",4);',
                  'builtin_strncpy(acStack_154 + sVar5,"e.cf",4);')
    return t
ok2 = with_backup(RG, m1, "反向1 run_game.c 退回 acStack_154", 1)

# 反向 2：FilePreEmu.c 退回归
def m2(t):
    return t.replace("  char * const ze_name = (char *)&local_158 + 4;\n",
                     "  char * const ze_name = (char *)&local_158 + 4;\n  gh_u1 auStack_154 [292];\n", 1
              ).replace("strupr(ze_name);", "strupr(auStack_154);", 1)
ok3 = with_backup(FP, m2, "反向2 FilePreEmu.c 退回 auStack_154", 1)

rc, out = run()
print(f"[{'OK' if rc == 0 else 'XX'}] 还原后复测: rc={rc} (期望 0)")
ok4 = rc == 0
sys.exit(0 if all([ok1, ok2, ok3, ok4]) else 1)
