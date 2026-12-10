import sys
sys.path.insert(0, 'tools')
src = open('tools/elf_sym_loc.py').read()
exec(src.split('for path in')[0])
p = sys.argv[1] if len(sys.argv) > 1 else 'build/rkgame.diag.inst'
tgts = [int(x, 16) for x in sys.argv[2:]] or [0x5c12a4, 0x5c1228, 0x5cc578, 0x5b82a4]
syms = [s for s in read_sym2(p) if s[1] > 0 and s[2]]
syms.sort()
for t in tgts:
    below = [s for s in syms if s[0] <= t]
    f = below[-1] if below else None
    if f:
        print('%#x -> %s + %#x  (size %#x)' % (t, f[2], t - f[0], f[1]))
    else:
        print('%#x -> ???' % t)