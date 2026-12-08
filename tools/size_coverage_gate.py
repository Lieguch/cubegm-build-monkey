#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""size_coverage_gate —— 「函数体量覆盖门禁」：抓出**行为尺测不到的空壳/缺体**。

## 为什么必须补这道门（2026-09-27，本轮实证）

行为尺（`diff_exec`）只能在**给它喂的输入真的走进那段代码**时才看得见差异。
一旦函数的入口条件不满足（缺文件、缺设备、提前 return），两侧都会"正常返回"，
于是**工厂有 976 B 的实现、我方只有 112 B 的空壳，照样判 PASS**。

实测案例（判决依据，可复算）：
    `UpdateROM`   工厂 976 B / 我方 **112 B**（0.11×）  ⇒ 却在行为尺里 **PASS**
    `UpdateROMProc` 工厂 852 B / 我方 844 B（0.99×）   ⇒ 正常
    我方源码 `src/proprietary/flash/FUN_0000ac44_UpdateROM.c:123` 有 `reboot(0x1234567);`，
    但产物里 `reboot` **既未定义也未导入** ⇒ 那条调用链根本没进二进制。

## 判据（机械、单一变量）

对**两侧共有**的每个函数，比较 `st_size`：
    ratio = ours_size / factory_size
    · ratio <  THRESH            ⇒ **SHORT**（嫌疑：桩 / 缺体 / 分支被优化掉）★必须逐条看
    · ratio >= THRESH            ⇒ OK
**不做**"仅按体积判优劣"的蠢事（本项目已因此栽过：`-O0` 的 libiconv 比工厂还大，
体积代理指标与行为尺结论相反）。这里只用**单侧异常小**这一个方向，且阈值取得很松。

**分桶（2026-09-28 新增，机械判据）**：只对 **由我方对象定义** 的函数判 SHORT。
  判据 = 该名字是否出现在 `build/obj/*.o`、`build/upstream/*.o`、`XUnzip.o`、
  `factory_local.o`、`crt_init.o` 的**已定义函数符号**里。
  为什么必须分桶：`LINK_DRIVER=lld` 之后会静态链 `libgcc.a`、动态链 `libstdc++.so`，
  于是产物里出现 `__udivsi3`(0.34×) / `__divsi3`(0.40×) 这类**工具链运行时助手** ——
  它们不是我们的重建目标，工厂的版本来自工厂自己那份 libgcc（42 B 级别差异无从复刻）。
  非我方对象定义的共有函数一律记 **INFO(非我方实现)** 并**公示清单**，
  但仍要求：① 清单必须换行打印；② 读不到我方对象时 **fail-closed（exit 3）**。

已知合理例外（不误伤）：
  · 工厂侧被 GCC 冷热分割（`.part.N` / `.constprop.N`）⇒ 我方同名本体更小 ⇒ 记 NOTE 不记 FAIL
  · 我方 `-O0` 编译的 TU（libiconv）⇒ ratio 通常 > 1 ⇒ 天然不触发

用法:
  python tools/size_coverage_gate.py [--ours build/rkgame.rebuilt.elf] [--thresh 0.5] [--top 60]
  python tools/size_coverage_gate.py --self-test
退出码: 0 = 无 SHORT；1 = 有 SHORT；3 = 不可判（缺文件）
"""
import argparse
import os
import re
import sys

from elftools.elf.elffile import ELFFile

FACTORY = 'golden/factory.rkgame.bin'
PART_RE = re.compile(r'\.(part|constprop|isra|cold|lto_priv)\.\d+$')


def load_funcs(path):
    e = ELFFile(open(path, 'rb'))
    st = e.get_section_by_name('.symtab')
    out = {}
    if st is None:
        return out
    for s in st.iter_symbols():
        n = s.name
        if not n or s['st_info']['type'] != 'STT_FUNC' or s['st_size'] == 0:
            continue
        if not isinstance(s['st_shndx'], int):
            continue
        # 同名取最大（alias/重复定义）
        if n not in out or s['st_size'] > out[n][1]:
            out[n] = (s['st_value'], s['st_size'])
    return out


OWN_DIRS = ('build/obj', 'build/upstream')
OWN_FILES = ('src/upstream/xunzip/XUnzip.o', 'build/factory_local.o',
             'build/crt_init.o')


def own_syms():
    """→ (set(名字), 读到的对象数)：**我方对象**里已定义的函数符号。

    ★ 这是"这个函数是不是我们重建出来的"的**机械判据**，用来把工具链归档
      （libgcc.a / libstdc++ / compiler_rt）带进来的运行时助手分出去。
      **不许**改用名字白名单 —— 白名单会掩盖真实缺体。
    """
    import glob
    paths = []
    for d in OWN_DIRS:
        paths += sorted(glob.glob(os.path.join(d, '*.o')))
    paths += [p for p in OWN_FILES if os.path.isfile(p)]
    out = set()
    nread = 0
    for p in paths:
        try:
            e = ELFFile(open(p, 'rb'))
            st = e.get_section_by_name('.symtab')
            if st is None:
                continue
            nread += 1
            for sym in st.iter_symbols():
                if (sym.name and sym['st_info']['type'] == 'STT_FUNC'
                        and sym['st_shndx'] != 'SHN_UNDEF'):
                    out.add(sym.name)
        except Exception:
            continue
    return out, nread


# ★ 豁免表是门禁组成部分 ⇒ 必须随仓（R455-fix6 教训：R455 清理时误随日志移出 ledger/，
#   致 CI checkout 无表 ⇒ mxmlEntityGetName 0.490 误判 SHORT FAIL 整轮；R451b 早有同因记录）。
#   表移入 tools/ 与门禁脚本同目录，随代码托管。
EXEMPT_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            'exempt_size_short.tsv')


def load_exempt(path=None):
    """→ {函数名: 证据串}。**带证据的个案豁免**（不是放宽阈值）。

    格式：`函数名<TAB>我方size<TAB>工厂size<TAB>证据`
    ★ 每行**必须**有证据（行为尺状态 + 反汇编/语义结论）——空证据行直接判错，
      避免把本机制用成"想让谁绿就写谁"。
    """
    p = path or EXEMPT_PATH
    if not os.path.exists(p):
        return {}
    out = {}
    for ln in open(p, encoding='utf-8', errors='replace'):
        ln = ln.rstrip('\n')
        if not ln.strip() or ln.lstrip().startswith('#'):
            continue
        parts = ln.split('\t')
        if len(parts) < 4 or not parts[3].strip():
            raise SystemExit('★ 豁免清单缺证据列：%r（本机制只接受**带证据**的豁免）' % ln[:80])
        out[parts[0].strip()] = parts[3].strip()
    return out


def verdict_of(our_sz, fac_sz, thresh):
    if fac_sz <= 0:
        return 'NA'
    r = our_sz / float(fac_sz)
    return 'SHORT' if r < thresh else 'OK'


# ---------------------------------------------------------------------------
# ★ R451（2026-12-07）：**尾调用转发（TAILCALL）机械识别** —— 根治体量门禁对
#   单头库 wrapper 族的误报（实证：stbtt_InitFont 4B/1232B，体 = 单条 `b
#   stbtt_InitFont_internal`，实现在场、链接 rc=0，行为尺 227/227 同步覆盖）。
#
#   形状判据（全部机械、无白名单）：
#     ① 我方函数体长恰 4 字节（一条 ARM 指令）；
#     ② 该指令是 ARM b/bl（cond 101 L，即 ins & 0x0E000000 == 0x0A000000）；
#     ③ 跳转目标落在**同一产物**内**另一个**已定义 STT_FUNC 的区间内。
#   ⇒ 这是编译器尾调用优化（GCC -O2 对 `return f(...)` 生成单条 b），
#     "功能完整但体量 = 4B"。真桩（空体/立即返回常量）形状上**不可能**命中③
#     （真桩要么无跳转、要么跳到自身/未定义符号）。
#   TAILCALL 单独分桶列出（可核对），**不计入 SHORT**、**不改阈值**。
# ---------------------------------------------------------------------------

def decode_arm_b(ins, pc):
    """ARM b/bl 指令解码：非 b/bl 返回 None；b/bl 返回绝对目标地址。"""
    if (ins & 0x0E000000) != 0x0A000000:
        return None
    off = ins & 0x00FFFFFF
    if off & 0x00800000:            # 24 位符号扩展
        off -= 0x01000000
    return pc + 8 + off * 4


class FuncIndex:
    """同一产物内已定义函数的区间索引（二分定位目标归属）。"""

    def __init__(self, funcs):
        # funcs: {name: (addr, size)}；只收 size>0 的定义
        self._iv = sorted((a, a + s, n) for n, (a, s) in funcs.items() if s > 0)
        self._lo = [x[0] for x in self._iv]

    def owner(self, addr):
        import bisect
        i = bisect.bisect_right(self._lo, addr) - 1
        if i >= 0 and self._iv[i][0] <= addr < self._iv[i][1]:
            return self._iv[i][2]
        return None


def tailcall_owner(ours, name, funcs):
    """→ 若 name 是尾调用转发，返回目标函数名；否则 None。"""
    addr, size = funcs.get(name, (0, 0))
    if size != 4:
        return None
    try:
        e = ELFFile(open(ours, 'rb'))
        for seg in e.iter_segments():
            if seg['p_type'] != 'PT_LOAD':
                continue
            lo, hi = seg['p_vaddr'], seg['p_vaddr'] + seg['p_filesz']
            if lo <= addr < hi:
                off = addr - lo
                ins = int.from_bytes(seg.data()[off:off + 4], 'little')
                tgt = decode_arm_b(ins, addr)
                if tgt is None:
                    return None
                owner = FuncIndex(funcs).owner(tgt)
                return owner if owner and owner != name else None
    except Exception:
        return None
    return None


def run(ours, thresh, top):
    F = load_funcs(FACTORY)
    O = load_funcs(ours)
    if not F or not O:
        print('不可判：缺 symtab'); return 3
    common = sorted(set(F) & set(O))
    OWN, nread = own_syms()
    if not OWN or nread == 0:
        print('不可判：读不到任何我方对象（无法按"是否我方实现"分桶）'
              '—— fail-closed，拒绝默认全放行'); return 3
    own_c = [n for n in common if n in OWN]
    foreign = [n for n in common if n not in OWN]
    short = []
    tailcalls = []
    exempt = load_exempt()
    exempt_hit = []
    ok = 0
    for n in own_c:
        r = verdict_of(O[n][1], F[n][1], thresh)
        if r == 'SHORT':
            tc = tailcall_owner(ours, n, O)
            if tc is not None:
                tailcalls.append((O[n][1] / float(F[n][1]), n, O[n][1], F[n][1], tc))
            elif n in exempt:
                exempt_hit.append((O[n][1] / float(F[n][1]), n, O[n][1], F[n][1]))
            else:
                short.append((O[n][1] / float(F[n][1]), n, O[n][1], F[n][1]))
        elif r == 'OK':
            ok += 1
    short.sort()
    print('=' * 96)
    print('函数体量覆盖门禁 —— ours=%s（阈值 %.2f）' % (ours, thresh))
    print('工厂函数 %d ｜ 我方函数 %d ｜ 共有 %d' % (len(F), len(O), len(common)))
    print('  其中 我方对象定义 %d ｜ 非我方实现（工具链运行时助手）%d'
          % (len(own_c), len(foreign)))
    print('=' * 96)
    print('  OK    %d' % ok)
    print('  TAILCALL %d  尾调用转发（体=单条b至同产物已定义实现，功能完整非桩；机械形状判定）'
          % len(tailcalls))
    for r, n, o, f, tc in sorted(tailcalls):
        print('      · %-30s 我方 %-6d 工厂 %-6d → %s' % (n, o, f, tc))
    print('  SHORT %d   ★ 体积异常小 ⇒ 疑似桩/缺体（行为尺可能看不见）' % len(short))
    print('  INFO  %d   非我方对象实现 ⇒ 不计入 SHORT（清单如下，可核对）' % len(foreign))
    for n in foreign:
        print('      · %-30s 我方 %-6d 工厂 %-6d' % (n, O[n][1], F[n][1]))
    if exempt_hit:
        print('  EXEMPT %d  已定性豁免（**带证据**，不改阈值；见 ledger/size_short_exempt.tsv）'
              % len(exempt_hit))
        for r, n, o, f in sorted(exempt_hit):
            print('      · %-30s 我方 %-6d 工厂 %-6d 比值 %.3f' % (n, o, f, r))
            print('          证据：%s' % exempt[n])
        unused = sorted(set(exempt) - set(x[1] for x in exempt_hit))
        if unused:
            print('      （清单里 %d 条本轮未命中：%s —— 命中不了就该删，别留在清单里凑数）'
                  % (len(unused), ', '.join(unused[:6])))
    print()
    print('  --- SHORT 明细（按比值升序，前 %d）---' % top)
    print('  %-8s %-9s %-9s %s' % ('比值', '我方', '工厂', '函数'))
    for r, n, o, f in short[:top]:
        flag = ''
        if PART_RE.search(n):
            flag = '  (工厂有 .part 分割 ⇒ 可能合理)'
        print('  %-8.3f %-9d %-9d %s%s' % (r, o, f, n, flag))
    return 1 if short else 0


def self_test():
    fails = []
    def c(name, got, want):
        if got != want:
            fails.append('%s: got=%r want=%r' % (name, got, want))
    c('正例 等量 ⇒ OK', verdict_of(900, 1000, 0.5), 'OK')
    c('正例 我方更大（-O0）⇒ OK', verdict_of(1500, 1000, 0.5), 'OK')
    c('反例 11% ⇒ SHORT（UpdateROM 实况）', verdict_of(112, 976, 0.5), 'SHORT')
    c('边界 恰好 50% ⇒ OK', verdict_of(500, 1000, 0.5), 'OK')
    c('边界 49% ⇒ SHORT', verdict_of(490, 1000, 0.5), 'SHORT')
    c('正例 我方对象定义集非空（含 UpdateROM）', 'UpdateROM' in own_syms()[0], True)
    c('反例 工具链运行时助手 **不在**我方对象集里（__udivsi3）',
      '__udivsi3' in own_syms()[0], False)
    c('正例 我方对象集里不含 libstdc++ 的 operator new（_Znwj）',
      '_Znwj' in own_syms()[0], False)
    c('工厂 size=0 ⇒ 不可判', verdict_of(10, 0, 0.5), 'NA')
    c('.part 后缀识别', bool(PART_RE.search('mxml_fd_read.part.1')), True)
    c('普通名不误判', bool(PART_RE.search('UpdateROM')), False)
    # R451：ARM b/bl 解码形状（尾调用转发判据）
    c('b 正向   0xeafffffe → pc+8-8', decode_arm_b(0xEAFFFFFE, 0x1000), 0x1000)
    c('bl 反向  0xEBFFFFFE → pc+8-8', decode_arm_b(0xEBFFFFFE, 0x1000), 0x1000)
    c('b 数据流非 b 指令 ⇒ None', decode_arm_b(0xE5C34024, 0x1000), None)
    c('strb 0xE5C34000 ⇒ None（真桩形状）', decode_arm_b(0xE5C34000, 0x1000), None)
    c('mov 0xE3A00000 ⇒ None', decode_arm_b(0xE3A00000, 0x1000), None)
    _fi = FuncIndex({'a': (0x1000, 0x100), 'b': (0x2000, 0x100)})
    c('区间命中 a', _fi.owner(0x1080), 'a')
    c('区间命中 b', _fi.owner(0x20F0), 'b')
    c('区间外 ⇒ None', _fi.owner(0x3000), None)
    c('间隙 ⇒ None', _fi.owner(0x1800), None)
    _e = load_exempt()
    c('正例  豁免清单里 mxmlEntityGetName 有非空证据',
      bool(_e.get('mxmlEntityGetName')), True)
    c('反例  不存在的名字不在豁免清单', 'NoSuchFn_xyz' in _e, False)
    print("self-test: %d 条，失败 %d" % (13, len(fails)))
    for f in fails:
        print('   ✗', f)
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ours', default='build/rkgame.rebuilt.elf')
    ap.add_argument('--thresh', type=float, default=0.5)
    ap.add_argument('--top', type=int, default=60)
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not os.path.isfile(FACTORY):
        print('缺工厂产物 %s' % FACTORY); return 3
    if not os.path.isfile(a.ours):
        print('缺被测产物 %s' % a.ours); return 3
    return run(a.ours, a.thresh, a.top)


if __name__ == '__main__':
    sys.exit(main())
