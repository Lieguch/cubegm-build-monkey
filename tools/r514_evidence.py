"""R514 evidence: (1) our r512 Load_Proc2 blx SetFrameSkip site (residual r0);
(2) fba.so all code sites touching g_fba_frame_addr/index GOT slots + frame-flag base;
(3) factory/our binary string search for g_fba symbols."""
import struct, sys
sys.path.insert(0, 'tools')
exec(open('tools/elf_sym_loc.py').read().split('for path in')[0])
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM

md = Cs(CS_ARCH_ARM, CS_MODE_ARM)

def load_segs(p):
    d = open(p, 'rb').read()
    e_phoff = struct.unpack_from('<I', d, 0x1c)[0]
    ep = struct.unpack_from('<H', d, 0x2a)[0]
    en = struct.unpack_from('<H', d, 0x2c)[0]
    segs = [struct.unpack_from('<6I', d, e_phoff + i * ep)[:6] for i in range(en)]
    segs = [(t, o, v, pa, f, m) for t, o, v, pa, f, m in segs if t == 1]
    return d, segs

def foff(segs, va):
    for t, o, v, pa, f, m in segs:
        if v <= va < v + f:
            return o + (va - v)
    return None

# ---------- Part 1: our r512 Load_Proc2 — find indirect blx + preceding r0 ----------
p = 'build/rkgame.diag.r512'
d, segs = load_segs(p)
syms = [(a, z, n) for a, z, n in read_sym2(p) if a and n]
lp2 = [x for x in syms if x[2] == 'Load_Proc2'][0]
o = foff(segs, lp2[0])
code = d[o:o + lp2[1]]
ins_list = list(md.disasm(code, lp2[0]))
print('===== OUR r512 Load_Proc2 @%#x size=%#x — all indirect blx with 12-instr context =====' % (lp2[0], lp2[1]))
for i, ins in enumerate(ins_list):
    if ins.mnemonic == 'blx':
        lo = max(0, i - 12)
        for j in range(lo, min(len(ins_list), i + 2)):
            mark = ' <== BLX' if j == i else ''
            print('%08x %-7s %s%s' % (ins_list[j].address, ins_list[j].mnemonic, ins_list[j].op_str, mark))
        print('---')

# ---------- Part 2: fba.so sites touching frame globals ----------
so = 'golden/sdcard_min/cores/libemu_fba.so'
d2 = open(so, 'rb').read()
# targets: GOT slots for g_fba_frame_index/addr (0x31c734/0x31c738), flag base 0x364abc,
#          and direct addresses of the globals
T = {0x31c734: 'GOT:g_fba_frame_index', 0x31c738: 'GOT:g_fba_frame_addr',
     0x364abc: '帧标志基址(+0x458)', 0x38f000: 'g_fba_frame_addr[0]',
     0x38f004: 'g_fba_frame_addr[1]', 0x38effc: 'g_fba_frame_index直址'}
hits = []
for off in range(0, 0x26d884 - 3, 4):
    w = struct.unpack_from('<I', d2, off)[0]
    if (w & 0xff7f0000) != 0xe59f0000:   # ldr rX,[pc,#imm]
        continue
    imm = w & 0xfff
    LA = (off + 8 + imm) & ~3
    if LA + 4 > len(d2):
        continue
    L = struct.unpack_from('<I', d2, LA)[0]
    rd = (w >> 12) & 0xf
    for k in range(1, 5):
        if off + 4 * k + 4 > len(d2):
            break
        w2 = struct.unpack_from('<I', d2, off + 4 * k)[0]
        # add rd, pc, rd  (cond=e, I=0, op=add, S=0, Rn=pc)
        if (w2 & 0xfff0f000) == 0xe008f000 and ((w2 >> 12) & 0xf) == rd and (w2 & 0xf) == rd:
            DA = (off + 4 * k + 8 + L) & 0xffffffff
            if DA in T:
                hits.append((off, DA, T[DA]))
            break
print('===== fba.so code sites (ldr-literal+add pc) hitting frame globals =====')
for a, da, tag in hits:
    print('%08x -> %#x %s' % (a, da, tag))
seen = set()
for a, da, tag in hits:
    key = a >> 4
    if key in seen:
        continue
    seen.add(key)
    print('---- context @%08x (%s) ----' % (a, tag))
    o2 = a - 24
    for ins in md.disasm(d2[o2:o2 + 56], a - 24):
        print('%08x %-7s %s' % (ins.address, ins.mnemonic, ins.op_str))

# ---------- Part 3: string search ----------
for p3 in ('golden/factory.rkgame.bin', 'build/rkgame.diag.r512', 'build/rkgame.diag_r363'):
    d3 = open(p3, 'rb').read()
    found = {s: d3.find(s) for s in (b'g_fba_frame_addr', b'g_fba_frame_index', b'SetFrameSkip\x00')}
    print('%s: %s' % (p3.split('/')[-1], {k.decode().rstrip(chr(0)): hex(v) for k, v in found.items()}))
