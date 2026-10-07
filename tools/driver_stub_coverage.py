#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""driver_stub_coverage.py —— driver.so 假桩覆盖门禁（第 162 轮新增）。

判据（全部机械、可复算）：
  1. 解析 `golden/sdcard_min/driver.so` 的 .dynsym UNDEF 全集（实测 65 项）。
  2. 每项按前缀归类：drmMode*/drm* → drm_stub.c；snd_pcm_* → alsa_stub.c；
     其余（libc/pthread/运行时）→ rootfs（设备真实 DSO 提供，无需桩）。
  3. 对前两类，检查对应 stub 源文本**逐字包含**该符号名与 `(` 调用/定义形态
     （`<stub>中符号名后跟 '('`）→ 视为已实现；否则报缺。
  ★ 判据强度如实声明：这是「符号出现在桩实现中」的源级判据；
     更强的判据（编出 armhf DSO 后比 dynsym）留给云开发正式构建链。
用法: python tools/driver_stub_coverage.py [--driver path] [--fail-any]
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..'))
DRIVER = os.path.join(ROOT, 'golden', 'sdcard_min', 'driver.so')
DRM_SRC = os.path.join(HERE, 'guest_shim', 'drm_stub.c')
ALSA_SRC = os.path.join(HERE, 'guest_shim', 'alsa_stub.c')

def dynsym_undef(path):
    import struct
    d = open(path, 'rb').read()
    assert d[:4] == b'\x7fELF' and d[4] == 1, '不是 ELF32'
    shoff = struct.unpack_from('<I', d, 0x20)[0]
    shentsize = struct.unpack_from('<H', d, 0x2E)[0]
    shnum = struct.unpack_from('<H', d, 0x30)[0]
    shs = [struct.unpack_from('<10I', d, shoff + i * shentsize)
           for i in range(shnum) if shoff + (i + 1) * shentsize <= len(d)]
    ds = next(s for s in shs if s[1] == 11)          # SHT_DYNSYM
    stroff = shs[ds[6]][4]                            # .dynstr off
    undef = []
    for i in range(ds[5] // 16):
        off = ds[4] + i * 16
        st_name, _v, _sz, st_info, _o, st_shndx = struct.unpack_from('<IIIBBH', d, off)
        if st_name and st_shndx == 0:
            end = d.index(b'\x00', stroff + st_name)
            undef.append(d[stroff + st_name:end].decode())
    return undef

def src_has_fn(src, sym):
    """源文本里 `<sym>(` 出现 ⇒ 有该符号的定义/声明/注释清单条目。"""
    return (sym + '(') in src

def main():
    fail_any = '--fail-any' in sys.argv
    drv = next((sys.argv[i + 1] for i, a in enumerate(sys.argv) if a == '--driver'), DRIVER)
    undef = sorted(set(dynsym_undef(drv)))
    drm = [s for s in undef if s.startswith('drm')]
    alsa = [s for s in undef if s.startswith('snd_pcm_')]
    rt = [s for s in undef if s not in set(drm) and s not in set(alsa)]
    dsrc = open(DRM_SRC, encoding='utf-8', errors='replace').read()
    asrc = open(ALSA_SRC, encoding='utf-8', errors='replace').read()
    missing = []
    rows = []
    for s in drm:
        ok = src_has_fn(dsrc, s)
        rows.append((s, 'drm_stub', ok))
        if not ok: missing.append(s)
    for s in alsa:
        ok = src_has_fn(asrc, s)
        rows.append((s, 'alsa_stub', ok))
        if not ok: missing.append(s)
    print('== driver.so = %s ==' % drv)
    print('UNDEF 全集 %d = DRM %d + ALSA %d + libc/pthread/运行时 %d' %
          (len(undef), len(drm), len(alsa), len(rt)))
    print('libc/pthread/运行时（rootfs 提供，无需桩）: %s' % ' '.join(rt))
    print('--- 需桩侧逐项判据 ---')
    for s, stub, ok in rows:
        print('  %s %-40s -> %s' % ('OK ' if ok else 'MISS', s, stub))
    print('--- 汇总 ---')
    print('需桩 %d 项：已覆盖 %d，缺失 %d' % (len(rows), len(rows) - len(missing), len(missing)))
    if missing:
        print('缺失: %s' % ' '.join(missing))
        print('★ 门禁 FAIL：%d 项需桩符号在桩实现中找不到' % len(missing))
        return 1
    print('门禁 PASS：假桩覆盖 driver.so 全部需桩 UNDEF。')
    return 0

if __name__ == '__main__':
    sys.exit(main())
