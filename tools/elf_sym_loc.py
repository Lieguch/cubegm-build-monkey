import struct, sys

def read_sym(p):
    d = open(p, 'rb').read()
    assert d[:4] == b'\x7fELF'
    is64 = d[4] == 2
    e_shoff = struct.unpack_from('<I', d, 0x20)[0]
    e_shentsize = struct.unpack_from('<H', d, 0x2e)[0]
    e_shnum = struct.unpack_from('<H', d, 0x30)[0]
    e_shstrndx = struct.unpack_from('<H', d, 0x32)[0]
    secs = []
    for i in range(e_shnum):
        s = e_shoff + i * e_shentsize
        name, typ, flags, addr, off, size = struct.unpack_from('<IIIIII', d, s)
        secs.append((name, typ, addr, off, size))
    # shstrtab
    shstr_off = secs[e_shstrndx][3]
    syms = []
    for (name, typ, addr, off, size) in secs:
        if typ in (2, 11):  # SYMTAB, DYNSYM
            strtab_off = 0
            n = size // 16  # Elf32_Sym = 16B
            for k in range(n):
                so = off + k * 16
                st_name, st_value, st_size, st_info = struct.unpack_from('<IIBB', d, so)
                # read name
                p2 = strtab_off + st_name
                e = d.index(b'\0', p2)
                nm = d[p2:e].decode('latin1')
                syms.append((st_value, st_size, nm))
    return syms

# strtab link: Elf32_Shdr has sh_link at offset 24 (index 6)
def read_sym2(p):
    d = open(p, 'rb').read()
    e_shoff = struct.unpack_from('<I', d, 0x20)[0]
    e_shentsize = struct.unpack_from('<H', d, 0x2e)[0]
    e_shnum = struct.unpack_from('<H', d, 0x30)[0]
    secs = []
    for i in range(e_shnum):
        s = e_shoff + i * e_shentsize
        vals = struct.unpack_from('<10I', d, s)
        secs.append(vals)
    out = []
    for vals in secs:
        name, typ, flags, addr, off, size, link, info, align, entsize = vals
        if typ in (2, 11):
            strtab = secs[link][4]
            n = size // 16
            for k in range(n):
                so = off + k * 16
                st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from('<IIIBBH', d, so)
                p2 = strtab + st_name
                e = d.index(b'\0', p2)
                out.append((st_value, st_size, d[p2:e].decode('latin1')))
    return out

for path in sys.argv[1:]:
    syms = read_sym2(path)
    syms = [s for s in syms if s[1] > 0 and s[2]]
    syms.sort()
    for target in (0x5b864c, 0x613114, 0x5c5c00, 0x5cf604, 0x5b7dd0, 0x5b8180, 0x5b9c50):
        below = [s for s in syms if s[0] <= target]
        f = below[-1] if below else None
        print('%s  %#x -> %s + %#x  (size %#x)' % (path, target, f[2] if f else '?', target - f[0] if f else 0, f[1] if f else 0))
    print('--- 函数总数:', len(syms))