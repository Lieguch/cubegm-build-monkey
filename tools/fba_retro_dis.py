"""R510: 从原厂 libemu_fba.so 导出 retro_* 符号并反汇编 retro_run 的 video_refresh 调用条件。
用法: python tools/fba_retro_dis.py [so路径]
"""
import sys, struct
from capstone import *
from elftools.elf.elffile import ELFFile

P = sys.argv[1] if len(sys.argv) > 1 else 'golden/sdcard_min/cores/libemu_fba.so'
f = open(P, 'rb')
elf = ELFFile(f)
syms = {}
for sec in elf.iter_sections():
    if sec.header['sh_type'] in ('SHT_DYNSYM', 'SHT_SYMTAB'):
        for s in sec.iter_symbols():
            n = s.name
            if n.startswith('retro_') and s['st_value']:
                syms.setdefault(n, (s['st_value'], s['st_size']))
print('retro_* 符号数:', len(syms))
for k in sorted(syms):
    print('  %-34s %#010x size=%#x' % (k, syms[k][0], syms[k][1]))

def off_of(va):
    for seg in elf.iter_segments():
        if seg['p_type'] == 'PT_LOAD':
            v = seg['p_vaddr']
            if v <= va < v + seg['p_filesz']:
                return seg['p_offset'] + (va - v)
    return None

f.seek(0)
d = f.read()
out = []
for fn in ('retro_run', 'retro_load_game', 'retro_get_system_av_info'):
    if fn not in syms:
        out.append('%s ABSENT' % fn)
        continue
    va, sz = syms[fn]
    o = off_of(va)
    mode = CS_MODE_THUMB if va & 1 else CS_MODE_ARM
    start = va & ~1
    md = Cs(CS_ARCH_ARM, mode)
    lines = []
    bls = []
    for ins in md.disasm(d[o:o + (sz or 0x400)], start):
        lines.append('%08x  %-8s %s' % (ins.address, ins.mnemonic, ins.op_str))
        if ins.mnemonic in ('bl', 'blx', 'b', 'bx') and len(bls) < 60:
            bls.append('%08x  %-4s %s' % (ins.address, ins.mnemonic, ins.op_str))
    out.append('===== %s @ %#x size=%#x (%s) =====' % (fn, start, sz, 'THUMB' if mode else 'ARM'))
    out.extend(lines[:int(sys.argv[2]) if len(sys.argv) > 2 else 60])
    out.append('--- 调用/跳转序列 ---')
    out.extend(bls)
open('report/_fba_retro_dis.txt', 'w').write('\n'.join(out))
print('写入 report/_fba_retro_dis.txt 共', len(out), '行')
