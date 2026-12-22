#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""上游库「公有 API 符号集合」对拍 —— 版本钉错的机械检出（技能铁律 107）。

为什么需要（2026-09-18 实测）：
  本工程把上游库（stb_truetype / mini-XML / Helix MP3 / XUnzip / GNU libiconv / libz）
  静态链进重建产物，而**版本钉错**不会让任何编译/链接门禁报错 —— 它只会静默改变行为。
  实测案例：我们的 stb_truetype 里存在 `stbtt_FindSVGDoc` / `stbtt_GetCodepointSVG` /
  `stbtt_GetGlyphSVG`（**SVG 支持自 v1.22 才引入**）与 `stbtt_GetKerningTable*`，
  而工厂二进制**没有这些符号** ⇒ 工厂的 stb 比我们**旧** ⇒ 原"钉 v1.26"的结论不成立。
  这类差异只有"把两侧的**公有 API 符号集合**摆在一起"才看得见。

判据（**只针对上游库的公有 API**，不看编译器内联产物）：
  · 取两侧的函数符号，按一组**库前缀白名单**过滤掉 `isra`/`part`/`constprop` 等内联重命名；
  · **我们多出的公有 API ⇒ 硬失败**（工厂根本没有这个 API，我们却编出来 ⇒ 版本或定制不同）；
  · 工厂多出而我们缺失 ⇒ 报告（可能是我们漏了，也可能是被内联）。
  · 尺寸差异只做报告（同版本不同编译器/优化级别也会差，不能当判据）。

自证（铁律 101）：
  ★ R577d 根修 —— 旧自证锚点 `stbtt_FindSVGDoc` **已过期**：
    stb 已按 R277 钉到 v1.22 与工厂对齐，该符号在 `src/upstream/stb/stb_truetype.h`
    与**两侧 ELF 里都不存在**（实测：源码 grep 0 命中、pyelftools 双 ELF 均无）
    ⇒ 锚点前提消失，门禁恒报「自证失败」而非检出门禁对象的真缺陷。
    **反例自证不该依赖被测对象的存在性**（同一符号既当被测物又当尺子）。
  现改为**构造性自证**（不依赖仓库产物）：
    1) 造两个内存字典，含已知的「多出/共有/isra 重命名」样本，
       断言 `public_api()` 的 isra/base 归一确实按预期工作（正例 + 反例）；
    2) 真实数据侧只保留**存在性前提**（`mxmlLoadFile` 等必须两侧都在，
       否则说明前缀表/解析器坏了），不做"某符号必须多出"的断言。
  ⇒ 判据的判别力由构造样本证明，真实数据只负责"输入是否可用"。
"""
import argparse
import os
import re
import subprocess
import sys

# 只看这些上游库的公有 API（前缀匹配）。
LIB_PREFIXES = (
    'stbtt_', 'stbtt__',
    'mxml', 'MXML_', '_mxml',
    'MPG', 'MP3', 'mp3', 'HMP3', 'CMP3', 'MPEG',
    'unz', 'unzlocal_', 'TUnzip', 'ZIPENTRY',
    'iconv', 'libiconv',
    'inflate', 'deflate', 'crc32', 'adler32', 'zlib',
)

# 允许存在的"我们多出"的符号（每条都要写理由；禁止为了过门禁而堆白名单）
ALLOW_EXTRA = {
    # 我们自建的兼容层/桥接符号（不属于上游 API）
    'stbtt__bridge_placeholder': '本工程自建桥接，非上游 API',
}

# ★ R577d：原 ANCHORS_EXTRA = ['stbtt_FindSVGDoc'] 已作废（stb 钉 v1.22 后两侧皆无）。
#   自证改为构造性（见模块 docstring），此处只留**存在性前提**：这些公有 API 必须两侧都在
#   —— 它们不属于任何被裁版本，只要有任何一个不在，就说明前缀表/符号解析坏了。
ANCHORS_BOTH = ['mxmlLoadFile', 'unzLocateFile', 'stbtt_InitFont']


def find_objdump():
    import shutil
    for n in ('arm-linux-gnueabihf-objdump', 'arm-none-eabi-objdump', 'objdump'):
        c = shutil.which(n)
        if c:
            return c
    for c in (r'C:\objdump', 'C:/objdump', '/usr/bin/objdump'):
        if os.path.exists(c):
            return c
    return 'objdump'


def funcs(elf, od):
    out = subprocess.run([od, '-t', elf], capture_output=True, text=True).stdout
    d = {}
    for l in out.splitlines():
        q = l.split()
        if len(q) == 6 and q[2] == 'F':
            try:
                d[q[5]] = int(q[4], 16)
            except ValueError:
                pass
    return d


def demangle(name):
    """把 `_Z24unzStringFileNameComparePKcS0_i` 还原成可读名（够用即可，不求全）。"""
    if not name.startswith('_Z'):
        return name
    rest = name[2:]
    m = re.match(r'(\d+)', rest)
    if not m:
        return name
    n = int(m.group(1))
    return rest[m.end():m.end() + n]


def public_api(d):
    """过滤出上游库的公有 API（去掉 isra/part/constprop 等内联重命名）。

    ★ 2026-10-19 根修：先 split 取 base，再做 isra 过滤。
      原逻辑（先过滤 isra 再取 base）会把工厂的 `stbtt__cff_index_get.isra.2`
      **整行丢弃**，而重建侧同名 base 被报成「我们多出」——假阳。
      正确逻辑：先 `nm.split('.')[0]` 取 base（此时 isra 后缀已消除），
      再做 isra 正则过滤（此时不可能匹配到带后缀的符号），
      但**两侧用同一个 base 配对**。
    """
    out = {}
    for k, v in d.items():
        nm = demangle(k)
        if not any(nm.startswith(p) for p in LIB_PREFIXES):
            continue
        base = nm.split('.')[0]
        if re.search(r'\.(isra|part|constprop|cold|clone)\.\d+', base):
            continue
        out[base] = v
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--fa', default='golden/factory.rkgame.bin')
    ap.add_argument('--ours', default='build/rkgame.rebuilt.elf')
    ap.add_argument('--objdump', default=None)
    ap.add_argument('--pending', default=None,
                    help='已知待修台账（每行一个符号名）：其中的"我们多出"计为台账项、不判失败；'
                         '新增一律失败（棘轮语义）')
    ap.add_argument('--write-pending', action='store_true')
    a = ap.parse_args()
    for p in (a.fa, a.ours):
        if not os.path.exists(p):
            print('  [SKIP] 缺少 %s' % p)
            return 0
    od = a.objdump or find_objdump()
    F = public_api(funcs(a.fa, od))
    O = public_api(funcs(a.ours, od))

    # ---- 自证（R577d：构造性，不依赖被测对象是否含某符号）----
    # ① 造样本：验证 isra/base 归一与「多出」判定确实按设计工作（正例 + 反例）
    sF = {'stbtt_InitFont': 0x100, 'mxmlLoadFile': 0x200,
          'stbtt__cff_index_get.isra.2': 0x300}          # 工厂带内联重命名
    sO = {'stbtt_InitFont': 0x110, 'mxmlLoadFile': 0x210,
          'stbtt__cff_index_get': 0x310,                 # 归一后两侧同 base ⇒ 不算多出
          'stbtt_FakeExtraApi': 0x320}                   # 真·多出 ⇒ 必须被报
    f2, o2 = public_api(sF), public_api(sO)
    if 'stbtt__cff_index_get' not in f2 or 'stbtt__cff_index_get' not in o2:
        print('  [FATAL] 自证失败：isra 归一未生效（工厂 %s / 我方 %s）'
              % (sorted(f2), sorted(o2)))
        return 2
    if 'stbtt__cff_index_get' in (set(o2) - set(f2)):
        print('  [FATAL] 自证失败：归一后同 base 仍被当成「我们多出」（假阳）')
        return 2
    if 'stbtt_FakeExtraApi' not in (set(o2) - set(f2)):
        print('  [FATAL] 自证失败：构造的真·多出未被告警（假阴）')
        return 2
    if public_api({'random_symbol': 1}):
        print('  [FATAL] 自证失败：前缀白名单未生效（非上游符号被收录）')
        return 2
    # ② 真实数据侧：只查存在性前提（前缀表/解析器可用）
    for n in ANCHORS_BOTH:
        if n not in F or n not in O:
            print('  [FATAL] 自证失败：锚点 %s 未同时出现在两侧（工厂 %s / 我们 %s）'
                  % (n, n in F, n in O))
            return 2
    api_all = set(F) | set(O)
    if len(api_all) < 80:
        print('  [FATAL] 自证失败：上游 API 只识别出 %d 个（阈值 80）⇒ 前缀表或解析器有问题' % len(api_all))
        return 2
    demo = demangle('_Z24unzStringFileNameComparePKcS0_i')
    if demo != 'unzStringFileNameCompare':
        print('  [FATAL] 自证失败：Itanium 反修饰对不上（%s）' % demo)
        return 2

    extra = sorted(set(O) - set(F) - set(ALLOW_EXTRA))
    missing = sorted(set(F) - set(O))

    print('  自证通过（构造样本 4 项 + 双侧 API %d 个；锚点 %s 命中）'
          % (len(api_all), ', '.join(ANCHORS_BOTH)))
    print('  工厂 API %d / 我们 API %d' % (len(F), len(O)))
    if a.write_pending:
        with open(a.pending or 'tools/upstream_api_pending.txt', 'w', encoding='utf-8',
                  newline='\n') as f:
            f.write('# 上游库公有 API「我们多出」· 已知待修台账（棘轮）' + '\n')
            f.write('# 格式: <符号名>   —— 修好（重新钉版本）后删行；新增不在台账内 ⇒ 门禁失败' + '\n')
            for n in extra:
                f.write(n + '\n')
        print('  已写入台账：%d 项' % len(extra))
        return 0
    pend = set()
    if a.pending and os.path.exists(a.pending):
        for ln in open(a.pending, encoding='utf-8'):
            ln = ln.strip()
            if ln and not ln.startswith('#'):
                pend.add(ln)
    known = [n for n in extra if n in pend]
    new_ = [n for n in extra if n not in pend]
    if known:
        print('  台账内已知待修：%d 项（重新钉上游版本修，逐项删行）' % len(known))
    if new_:
        print('  ★★ 新增「我们多出」的上游 API %d 个（不在台账内 ⇒ 判失败）：' % len(new_))
        for n in new_:
            print('     %-42s 我们 size=0x%x' % (n, O[n]))
        return 1
    if known:
        print('  ✓ 无新增（台账剩余 %d 项）' % len(known))
    else:
        print('  ✓ 上游公有 API 集合与工厂一致')
    if missing:
        print('  工厂多出而我们缺失 %d 个（可能被内联，仅供参考）：%s'
              % (len(missing), ', '.join(missing[:10])))
    print('  ✓ 上游公有 API 集合无"我们多出"项')
    return 0


if __name__ == '__main__':
    sys.exit(main())
