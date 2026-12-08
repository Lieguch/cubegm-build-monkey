import re
p = "tools/mmio_access_audit.py"
s = open(p, encoding="utf-8").read()
old = """            if omin < fmin:
                if inscope:
                    fails.append((nm, off, fmin, omin,
                                  sorted(w for w in fw), sorted(w for w in oo[off])))
                else:
                    noise += 1"""
new = """            if omin < fmin:
                if inscope:
                    fails.append((nm, off, fmin, omin,
                                  sorted(w for w in fw), sorted(w for w in oo[off])))
                else:
                    noise += 1
                    noises.append((nm, off, fmin, omin, sorted(fw), sorted(oo[off])))"""
assert s.count(old) == 1, "main pattern"
s = s.replace(old, new)
old3 = """    checked_fn = 0
    checked_off = 0"""
new3 = """    checked_fn = 0
    checked_off = 0
    noises = []"""
assert s.count(old3) == 1, "init pattern"
s = s.replace(old3, new3)
m = re.search(r"( *)if noise:\n( *)print\('.*范围外的同类偏差[^\n]+\n", s)
assert m, "noise print pattern"
indent = m.group(1)
rep = (m.group(0)
       + indent + "    for nm, off, fmin, omin, fws, ows in noises[:40]:\n"
       + indent + "        print('     [N] %-42s +%-6d F%d(%s) O%d(%s)'\n"
       + indent + "              % (nm[:42], off, fmin, fws, omin, ows))\n")
s = s.replace(m.group(0), rep)
open(p, "w", encoding="utf-8", newline="\n").write(s)
print("patched ok")
