"""R506: 工厂 CheckCurrentFileCoherencyHeader(0x119fc,183) + TUnzip::Close(0x129ac,17) 逐指令反汇编导出"""
import struct, sys
from capstone import *

P = 'golden/factory.rkgame.bin'
d = open(P, 'rb').read()
e_phoff = struct.unpack_from('<I', d, 0x1c)[0]
e_phentsize = struct.unpack_from('<H', d, 0x2a)[0]
e_phnum = struct.unpack_from('<H', d, 0x2c)[0]
segs = []
for i in range(e_phnum):
    q = e_phoff + i * e_phentsize
    t, off, va, pa, fsz, msz, fl, al = struct.unpack_from('<8I', d, q)
    if t == 1:
        segs.append((va, off, fsz))

def dis(addr, n, label, out):
    for va, off, fsz in segs:
        if va <= addr < va + fsz:
            f = off + (addr - va)
            md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
            lines = ['===== %s @ %#x (n=%d) =====' % (label, addr, n)]
            cnt = 0
            for ins in md.disasm(d[f:f + n * 4 + 64], addr):
                if cnt >= n:
                    break
                # 解析 bl/b 目标为函数名
                tgt = ''
                if ins.mnemonic in ('bl', 'b', 'blx', 'bx') and ins.op_str.startswith('#'):
                    try:
                        tv = int(ins.op_str[1:], 16) if ins.op_str[1:].startswith('0x') else int(ins.op_str[1:])
                        tgt = '  ; ->%#x' % tv
                    except ValueError:
                        pass
                lines.append('%06x  %-8s %s%s' % (ins.address, ins.mnemonic, ins.op_str, tgt))
                cnt += 1
            out.extend(lines)
            return True
    out.append('%s @ %#x NOT FOUND' % (label, addr))
    return False

out = []
dis(0x119fc, 183, 'unzlocal_CheckCurrentFileCoherencyHeader', out)
out.append('')
dis(0x129ac, 17, 'TUnzip::Close', out)
open('report/_r506_factory_dis.txt', 'w').write('\n'.join(out))
print('\n'.join(out[:12]))
print('... 共', len(out), '行 -> report/_r506_factory_dis.txt')