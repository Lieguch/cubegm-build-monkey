"""R506: 工厂函数内 PC-literal → GOT → 全局符号 二级解引用，找出指定全局的读写点。
用法: python tools/lit_sym.py <elf> <func_addr_hex> <n_insns> <target_global_hex>
"""
import struct, sys
from capstone import *

def load_segs(d):
    e_phoff = struct.unpack_from('<I', d, 0x1c)[0]
    e_phentsize = struct.unpack_from('<H', d, 0x2a)[0]
    e_phnum = struct.unpack_from('<H', d, 0x2c)[0]
    segs = []
    for i in range(e_phnum):
        q = e_phoff + i * e_phentsize
        t, off, va, pa, fsz, msz = struct.unpack_from('<6I', d, q)[:6]
        if t == 1:
            segs.append((va, off, fsz))
    return segs

def va2off(segs, va):
    for s, off, fsz in segs:
        if s <= va < s + fsz:
            return off + (va - s)
    return None

sys.path.insert(0, 'tools')
_execsrc = open('tools/elf_sym_loc.py').read()
_g = {}
exec(_execsrc.split('for path in')[0], _g)
_g['_syms_cache'] = {}
def _sym_of(path):
    if path in _g['_syms_cache']: return _g['_syms_cache'][path]
    ss = [s for s in _g['read_sym2'](path) if s[1] > 0 and s[2]]
    ss.sort()
    def sym(va):
        b = [x for x in ss if x[0] <= va]
        return '%s+%#x' % (b[-1][2], va - b[-1][0]) if b else '?'
    _g['_syms_cache'][path] = sym
    return sym

def main():
    path, faddr, n, target = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3]), int(sys.argv[4], 16)
    d = open(path, 'rb').read()
    segs = load_segs(d)
    def sym(va):
        return _sym_of(path)(va)
    o = va2off(segs, faddr)
    md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    regs = {}          # rN -> int value (known only)
    out = []
    for ins in md.disasm(d[o:o + n * 4 + 32], faddr):
        m, op = ins.mnemonic, ins.op_str
        a = ins.address
        v = None
        # pc-literal ldr rX, [pc, #imm]
        if m == 'ldr' and op.startswith('r') and ', [pc' in op:
            try:
                rd = int(op.split(',')[0])
                imm = int(op.split('#')[1])
                lit = struct.unpack_from('<I', d, va2off(segs, (a + 8 + imm) & ~3))[0]
                regs[rd] = lit
            except Exception:
                pass
        elif m == 'add' and op.startswith('r') and ', pc' in op:
            try:
                rd = int(op.split(',')[0])
                regs[rd] = (a + 8) + regs.get(int(op.split(',')[1]), 0)
                # add rX, pc, rY : literal pattern (add r1, pc, r1) => rX = pc+8 + lit(rY old)
                # 实际工厂: ldr rX,[pc,#imm]; add rX, pc, rX => rX = (a+8)+lit
                # 若 op 里寄存器同名: rX = (a+8) + regs[rX] (刚被ldr设置)
            except Exception:
                pass
        elif m == 'mov' and ', #' in op:
            try:
                rd = int(op.split(',')[0]); imm = int(op.split('#')[1], 0)
                regs[rd] = imm
            except Exception:
                pass
        # ldr rX, [r7, rY] -> rX = [r7_base + regs[rY]]
        if m == 'ldr' and '[r7' in op and ',' in op:
            try:
                rd = int(op.split(',')[0])
                if '[' in op and ', r' in op:
                    idx = op.split(', ')[1].strip('[]')
                    if idx.startswith('r'):
                        va = regs.get(7, 0) + regs.get(int(idx[1:]), 0)
                        off2 = va2off(segs, va)
                        if off2 is not None:
                            regs[rd] = struct.unpack_from('<I', d, off2)[0]
            except Exception:
                pass
        # 关注 str 到 regs[x]==target
        if m in ('str', 'strb', 'strh', 'ldrb'):
            ops = op.split(',')
            try:
                # str rZ, [rX] or [rX, #imm] or [rX, rY]
                base_txt = ops[1].strip()
                rb = int(base_txt[base_txt.index('[') + 1:].split(',')[0].split('#')[0].strip(']'))
                base = regs.get(rb, None)
                if base is not None and base == target:
                    src_reg = int(ops[0])
                    src = regs.get(src_reg, None)
                    out.append('%06x %-6s %s   | base=r%d=%#x(%s) val=%s' % (a, m, op, rb, base, sym(base), hex(src) if src is not None else '?'))
            except Exception:
                pass
    if out:
        print('=== FrameSkip(%#x) 访问点 ===' % target)
        for l in out:
            print(l)
    else:
        print('函数内未见直接 r7-GOT 访问 FrameSkip（可能经其它基址寄存器）')

main()