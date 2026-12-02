#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""lint_stack_alias.py —— 「Ghidra 重叠栈别名」门禁（R340，源码级，秒级）。

## 病灶（2026-12-02，28 轮「zip ROM 显示 0.00% 后重启」根因）
Ghidra 把 ZIPENTRY **内部指针** sp-0x154（= 缓冲 sp-0x158 + 4 = ZIPENTRY.name）
导出成一个**独立数组** `gh_u1 auStack_154[292]` / `char acStack_154[4]`。
重建源码里它就成了另一块**未初始化栈垃圾**：
    strupr(acStack_154);  pcVar1 = GetFilenameExt(acStack_154);
而工厂机器码（tool/factory_t1.txt run_game 指令 136-141 / FilePreEmu 124-128）是
    add sl, sp, #28   ; = ZIPENTRY+4 = ze.name
    bl  @strupr       ; r0 = sl
⇒ 我方对栈垃圾 strupr（越界写）→ GetFilenameExt(垃圾) → strcpy 溢出 → GetCoreIndex 查错。
该缺陷只在 zip 分支执行 ⇒ MD .bin 直读不崩、街机/SFC zip 必崩。
链接期全部门禁（符号/几何/体量/立即数）看不见它：它是**栈别名**，不是符号/常量。

## 判据（fail-closed，无需豁免清单即可精确命中）
对 src/proprietary/**/*.c：
  凡读函数 strupr / GetFilenameExt / strlen / strcmp / strstr / strchr / atoi 的第 1 字符串实参 X，
  或 strcpy 的源实参 X，是裸标识符 `(a[cu])?Stack_[0-9a-f]+`，
  且**同文件内 X 没有任何写入点**
  （写函数第 1 参：strcpy/strncpy/strcat/strncat/memset/memcpy/snprintf/sprintf/
    fgets/gets/scanf/sscanf/fscanf/mui_extract_basename/extract_basepath/builtin_strncpy/
    code_convert_constprop_22/realpath；或 `&X` 取址；或 `X[...] =` 元素赋值）
  ⇒ 判定：**从未被写入的栈缓冲被当 C 字符串读** = Ghidra 重叠栈别名缺陷 ⇒ FAIL。
  有写入点者仅 INFO（不判决）。tools/lint_stack_alias_exempt.txt 仅作人工兜底。
退出码：0 = PASS；1 = FAIL。
自测（双向，R340 实测）：修复态 PASS；run_game.c `strupr(ze_name)` 退回 `strupr(acStack_154)` ⇒ FAIL。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src", "proprietary")
EXEMPT = os.path.join(ROOT, "tools", "lint_stack_alias_exempt.txt")

ALIAS = r"(?P<x>(?:a[cu])?Stack_[0-9a-f]+)"
RULES = [
    (re.compile(r"\bstrupr\s*\(\s*" + ALIAS + r"\b"), "strupr"),
    (re.compile(r"\bGetFilenameExt\s*\(\s*" + ALIAS + r"\b"), "GetFilenameExt"),
    (re.compile(r"\bstrlen\s*\(\s*" + ALIAS + r"\b"), "strlen"),
    (re.compile(r"\bstrcmp\s*\(\s*" + ALIAS + r"\b"), "strcmp"),
    (re.compile(r"\bstrstr\s*\(\s*" + ALIAS + r"\b"), "strstr"),
    (re.compile(r"\bstrchr\s*\(\s*" + ALIAS + r"\b"), "strchr"),
    (re.compile(r"\batoi\s*\(\s*" + ALIAS + r"\b"), "atoi"),
    (re.compile(r"\bstrcpy\s*\(\s*[^,()]+,\s*" + ALIAS + r"\b"), "strcpy(src)"),
]
WRITE_1ST = ("strcpy", "strncpy", "strcat", "strncat", "memset", "memcpy", "snprintf", "sprintf",
             "fgets", "gets", "scanf", "sscanf", "fscanf", "mui_extract_basename",
             "extract_basepath", "builtin_strncpy", "code_convert_constprop_22", "realpath")


def has_write_point(text, x):
    """同文件内 X 是否被写入（写函数**裸**第 1 参 X / &X / X[...] =）。
    `X + off` 这类带偏移的写不算完整写入点（R340 反向自测：run_game.c 0x800 分支
    `builtin_strncpy(acStack_154 + sVar5, ...)` 正是同族缺陷，不得当作写入点放行）。"""
    for w in WRITE_1ST:
        if re.search(r"\b" + re.escape(w) + r"\s*\(\s*(?:\([^)]*\)\s*)?&?" + re.escape(x) + r"\s*,", text):
            return True, w
    if re.search(r"&" + re.escape(x) + r"\b", text):
        return True, "&X"
    if re.search(r"\b" + re.escape(x) + r"\s*\[[^\]]*\]\s*=[^=]", text):
        return True, "X[]=..."
    return False, ""


def load_exempt():
    s = set()
    if os.path.exists(EXEMPT):
        with open(EXEMPT, encoding="utf-8") as f:
            for ln in f:
                ln = ln.split("#", 1)[0].strip()
                if ln:
                    s.add(ln)
    return s


def main():
    exempt = load_exempt()
    fails, infos = [], []
    scanned = 0
    for dp, _, fs in os.walk(SRC):
        for fn in fs:
            if not fn.endswith(".c"):
                continue
            p = os.path.join(dp, fn)
            rel = os.path.relpath(p, ROOT).replace("\\", "/")
            try:
                text = open(p, encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            scanned += 1
            for i, line in enumerate(text.split("\n"), 1):
                if line.lstrip().startswith(("*", "/*", "//")):
                    continue
                for rx, name in RULES:
                    m = rx.search(line)
                    if not m:
                        continue
                    x = m.group("x")
                    if f"{rel}:{i}" in exempt:
                        continue
                    hw, how = has_write_point(text, x)
                    tag = f"{rel}:{i}: {name}({x}) -> {line.strip()[:100]}"
                    if hw:
                        infos.append(tag + f"   [INFO 有写入点: {how}]")
                    else:
                        fails.append(tag + "   [★ 同文件无任何写入点 = 读栈垃圾]")
    print("== Ghidra 重叠栈别名门禁（防『ZIPENTRY 内部指针被导出成独立栈数组』）==")
    print(f"  已扫描 {scanned} 个专有源文件；豁免登记 {len(exempt)} 条")
    if infos:
        print(f"  INFO {len(infos)} 处（有写入点，不判决）：")
        for t in infos:
            print("    " + t)
    if fails:
        print(f"  ★★ FAIL {len(fails)} 处（从未被写入的栈缓冲被当 C 字符串读）：")
        for t in fails:
            print("    " + t)
        print("  ---- 判决：FAIL ----")
        return 1
    print("  ---- 判决：PASS ----")
    return 0


if __name__ == "__main__":
    sys.exit(main())
