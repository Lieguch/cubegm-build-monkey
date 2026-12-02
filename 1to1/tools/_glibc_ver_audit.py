# -*- coding: utf-8 -*-
"""精确列出 ELF 每个版本需求(Vernaux)被多少动态符号引用；重点看 >GLIBC_2.7 的版本是否真有符号绑定。"""
import struct
import sys
from elftools.elf.elffile import ELFFile

for fn in sys.argv[1:]:
    e = ELFFile(open(fn, 'rb'))
    vd = e.get_section_by_name('.gnu.version_r')
    vs = e.get_section_by_name('.gnu.version')
    dyn = e.get_section_by_name('.dynsym')
    byidx = {}
    for ver, auxs in vd.iter_versions():
        for a in auxs:
            nm = a.name.decode() if isinstance(a.name, bytes) else str(a.name)
            byidx[a.entry['vna_other'] & 0x7fff] = nm
    data = vs.data()
    refs = {}
    for i in range(len(data) // 2):
        v, = struct.unpack_from('<H', data, i * 2)
        nm = byidx.get(v & 0x7fff, '(local/none %d)' % (v & 0x7fff))
        refs.setdefault(nm, []).append(dyn.get_symbol(i).name)
    print(f"== {fn} ==")
    for nm in sorted(byidx.values()):
        r = refs.get(nm, [])
        print(f"  {nm:22s} Vernaux存在  符号引用={len(r)}  {sorted(r)[:12]}")
    # .dynstr 里出现的 GLIBC_2.x 字符串
    ds = e.get_section_by_name('.dynstr').data()
    import re
    print("  .dynstr 含 GLIBC_2.x 字符串:", sorted(set(m.decode() for m in re.findall(rb'GLIBC_2\.\d+', ds))))
