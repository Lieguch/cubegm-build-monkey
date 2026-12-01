#!/usr/bin/env python3
"""R336: 生成工厂 zip 区字节镜像（.fimg_zip）+ 符号别名。
提取工厂 factory.rkgame.bin 的 0x109fc-0x1316c 区（lufopen..IsZipHandleU），
区外 bl 调用改写为汇编符号引用（R_ARM 重定位由链接器解析），
其余字节原样保留（区内相对偏移天然正确、绝对数据引用由 .fimg_* VMA 复刻保证）。
输出：src/data/zipimg/factory_zip.S + 切片 .bin
需要：arm-linux-gnueabihf-objdump/nm 在 PATH。"""
import subprocess, sys, os, re

FAC = sys.argv[1] if len(sys.argv) > 1 else "golden/factory.rkgame.bin"
OUTD = sys.argv[2] if len(sys.argv) > 2 else "src/data/zipimg"
START, END = 0x109fc, 0x1316c

PLT_MAP = {
    "memcpy": "memcpy", "malloc": "malloc", "free": "free",
    "_Znwj": "_Znwj", "_ZdlPv": "_ZdlPv", "_ZdaPv": "_ZdaPv", "_Znaj": "_Znaj",
    "strcpy": "strcpy", "strncpy": "strncpy", "strlen": "strlen",
    "strcmp": "strcmp", "memset": "memset", "fwrite": "fwrite",
    "ftell": "ftell", "fread": "fread", "fseek": "fseek",
    "fclose": "fclose", "fopen": "fopen",
}
AUX_MAP = {
    "timet2filetimel": "_Z14timet2filetimel",
    "ucrc32": "ucrc32",
    "strcmpcasenosensitive_internal": "_Z30strcmpcasenosensitive_internalPKcS0_",
    # inflate 族在工厂 .text 内（zip 区之前 @0x104b0），objdump 给的是 mangled 名
    "_Z7inflateP10z_stream_si": "_Z7inflateP10z_stream_si",
    "_Z12inflateInit2P10z_stream_s": "_Z12inflateInit2P10z_stream_s",
    "_Z10inflateEndP10z_stream_s": "_Z10inflateEndP10z_stream_s",
    "__udivsi3": "__udivsi3",
    "spi_memcpy": "spi_memcpy",
}

# 1. objdump 反汇编提取区，收集全部 bl/blx
dis = subprocess.run(
    ["arm-linux-gnueabihf-objdump", "-d", "--no-show-raw-insn",
     "--start-address=%s" % hex(START), "--stop-address=%s" % hex(END), FAC],
    capture_output=True, text=True).stdout
bls = []
pat = re.compile(r"^\s*([0-9a-f]+):\s+(bl|blx)\s+([0-9a-f]+)\s+<([^>]+)>")
for line in dis.splitlines():
    m = pat.match(line)
    if not m:
        continue
    bls.append((int(m.group(1), 16), int(m.group(3), 16), m.group(4)))

# 2. 分类
rewrites = {}
unknown = []
for src, tgt, name in bls:
    off = src - START
    if START <= tgt < END:
        continue  # 区内相对，不改
    base = name.split("+")[0].strip()
    base = re.sub(r"@plt$", "", base)
    if base in PLT_MAP:
        rewrites[off] = PLT_MAP[base]
    elif base in AUX_MAP:
        rewrites[off] = AUX_MAP[base]
    else:
        unknown.append((hex(src), name, hex(tgt)))
if unknown:
    print("!!! 未映射的区外调用（中止）:")
    for u in unknown[:30]:
        print("  ", u)
    sys.exit(1)
print("bl 收集: %d 条; 需改写: %d 条; 区内相对: %d 条" % (len(bls), len(rewrites), len(bls) - len(rewrites)))

# 3. 读工厂字节，切片（每个被改写的 bl 位置切片）
data = open(FAC, "rb").read()
region = data[START:END]
offs = sorted(rewrites)
pieces = []
prev = 0
for o in offs:
    pieces.append((prev, o))
    prev = o + 4
pieces.append((prev, len(region)))

os.makedirs(OUTD, exist_ok=True)
for i, (a, b) in enumerate(pieces):
    if b > a:
        open(os.path.join(OUTD, "z%d.bin" % i), "wb").write(region[a:b])

# 4. 区内符号（nm）
nm = subprocess.run(["arm-linux-gnueabihf-nm", "-S", FAC], capture_output=True, text=True).stdout
intern = []
# R336：重建源码已定义的外层包装符号不导出别名（否则 duplicate symbol）
EXCLUDE = {
    "OpenZipU", "CloseZipU", "GetZipItemA", "FindZipItemA", "UnzipItem",
    "IsZipHandleU",
    "_Z11GetZipItemWP6HZIP__iP9ZIPENTRYW",
    "_Z12FindZipItemWP6HZIP__PKchPiP9ZIPENTRYW",
    # XUnzip.o 保留 global 的辅助符号（镜像 bl 需引用其重建实现；它们本身也在区内，
    # 不排除会 duplicate）
    "_Z14timet2filetimel",
    "_Z30strcmpcasenosensitive_internalPKcS0_",
}
for line in nm.splitlines():
    p = line.split()
    if len(p) == 4 and p[2] in ("t", "T") and START <= int(p[0], 16) < END:
        if p[3] not in EXCLUDE:
            intern.append((int(p[0], 16), p[3]))

# 5. 生成 .S
S = ['/* 自动生成 R336：工厂 zip 区字节镜像（tools/mk_fimg_zip.py）——请勿手改 */',
     '/* 区外 bl 已改写为符号引用（重定位由链接器解析到重建/libc）；',
     ' * 区内函数保持工厂原样；绝对数据引用由 .fimg_* VMA 复刻保证 */',
     '',
     '\t.section .fimg_zip,"ax",%progbits',
     '\t.globl __fzip_base',
     '\t.type __fzip_base, %function',
     '__fzip_base:']
for i, (a, b) in enumerate(pieces):
    if b > a:
        S.append('\t.incbin "src/data/zipimg/z%d.bin"  @ 区内 +%s' % (i, hex(a)))
    if i < len(offs):
        o = offs[i]
        S.append('\tbl %s  @ 原工厂 bl @%s' % (rewrites[o], hex(START + o)))
S.append('\t.size __fzip_base, %d' % len(region))
S.append('')
for addr, name in intern:
    off = addr - START
    S.append('\t.globl %s' % name)
    S.append('\t.set %s, __fzip_base + %d' % (name, off))
open(os.path.join(OUTD, "factory_zip.S"), "w").write("\n".join(S) + "\n")
print("区内函数别名: %d 个" % len(intern))
print("产出:", OUTD)
for f in sorted(os.listdir(OUTD)):
    print("  ", f, os.path.getsize(os.path.join(OUTD, f)))
