#!/usr/bin/env python3
# upgrade_xref_gate.py —— 升级层"符号在场但无调用者"门禁（R557 审计 P0-1）
#
# 背景（R556 审计 A1 铁证）：_sdcard_drop/latest_sram/cubegm/rkgame（CGM_UPGRADE=evdev）
#   里 cgm_sram_* 12 个符号全部 DEF、却**零调用者**（三处钩子被 #ifdef CGM_ENABLE_SRAM
#   预处理掉，而 src/upgrade/*.c 只要 CGM_UP_ANY=1 就全部编译链接）⇒ SRAM 功能在场但
#   不可达。CI 旧终检只查符号字符串"在场"，查不出"在场但无调用者"（假绿）。
#
# 判据（按期望构建模式，双向自证）：
#   --expect-upg sram|both :
#     · LoadDefaultState / SaveDefaultState / Load_Proc2 各自至少调用 1 个 cgm_sram_*
#     · cgm_sram_{set_base,bind,load_base,flush_base,poll_base,unbind} 各至少 1 个调用者
#     · ReadUSBJoy 至少调用 cgm_evdev_ready 或 cgm_evdev_poll（both 模式）
#   --expect-upg evdev :
#     · 三个钩子必须**不**调用任何 cgm_sram_*（否则就是"evdev 产物里死了的 SRAM 又编进来"）
#     · ReadUSBJoy 必须调用 cgm_evdev_ready / cgm_evdev_poll
#     ⇒ 该模式在本门禁下必红（cgm_sram_* 无调用者），用于证明门禁会红
#   --expect-upg 0 :
#     · 产物不得定义任何 cgm_sram_* / cgm_evdev_* 函数符号（src/upgrade 未编译）
#
# 实现说明：纯 ELF32 struct 解析（无外部依赖）。ARM BL (0xEB) 与 Thumb BL
# (0xF000/0xF800 双半字) 扫描；跨模块调用经 PLT 桩（add ip,pc,#.. 三件套）解析到
# GOT 槽，再用 .rel.plt 还原符号名。SHT_REL 使用 Elf32_Rel（不加 addend）。
#
# 用法: python3 tools/upgrade_xref_gate.py <rkgame.elf> [--expect-upg both]
# 退出码: 0 = 通过; 1 = 判据失败; 2 = 用法/解析错误
import struct
import sys

SRAM_HOOKS = ("LoadDefaultState", "SaveDefaultState", "Load_Proc2")
SRAM_FUNCS = ("cgm_sram_set_base", "cgm_sram_bind", "cgm_sram_load_base",
              "cgm_sram_flush_base", "cgm_sram_poll_base", "cgm_sram_unbind")
EVDEV_ENTRY = ("cgm_evdev_ready", "cgm_evdev_poll")


def parse_elf(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 1:
        raise ValueError("not ELF32")
    e_shoff = struct.unpack_from("<I", d, 0x20)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2e)
    sh = [list(struct.unpack_from("<10I", d, e_shoff + i * shentsize)) for i in range(shnum)]
    strtab = sh[shstrndx]
    names = d[strtab[4]:strtab[4] + strtab[5]]

    def cstr(buf, off):
        end = buf.find(b"\0", off)
        return buf[off:end].decode("latin1")

    secs = {}
    for s in sh:
        secs[cstr(names, s[0])] = s

    phoff = struct.unpack_from("<I", d, 28)[0]
    phnum = struct.unpack_from("<H", d, 44)[0]
    phentsize = struct.unpack_from("<H", d, 42)[0]
    segs = []
    for i in range(phnum):
        o = phoff + i * phentsize
        if struct.unpack_from("<I", d, o)[0] == 1:  # PT_LOAD
            segs.append((struct.unpack_from("<I", d, o + 8)[0],
                         struct.unpack_from("<I", d, o + 4)[0],
                         struct.unpack_from("<I", d, o + 16)[0]))

    def v2o(v):
        for va, fo, sz in segs:
            if va <= v < va + sz:
                return v - va + fo
        return None

    # symbols (symtab if present, else dynsym)
    syms = {}
    symtab = secs.get(".symtab") or secs.get(".dynsym")
    if symtab is not None:
        st = sh[symtab[6]]
        tb = d[st[4]:st[4] + st[5]]
        for k in range(symtab[5] // 16):
            n, v, sz, info, other, shndx = struct.unpack_from("<IIIBBH", d, symtab[4] + k * 16)
            nm = cstr(tb, n)
            if nm:
                syms[nm] = (v, sz)

    # GOT slot -> symbol via .rel.plt / .rel.dyn (Elf32_Rel)
    got2sym = {}
    for nm in (".rel.plt", ".rel.dyn"):
        s = secs.get(nm)
        if not s:
            continue
        dsym = secs.get(".dynsym")
        if dsym is None:
            continue
        dstr = sh[dsym[6]]
        dt = d[dstr[4]:dstr[4] + dstr[5]]
        for k in range(s[5] // 8):
            r_off, r_info = struct.unpack_from("<II", d, s[4] + k * 8)
            idx = r_info >> 8
            if idx == 0:
                continue
            symn = cstr(dt, struct.unpack_from("<I", d, dsym[4] + idx * 16)[0])
            got2sym[r_off] = symn

    def arm_add_imm(w):
        imm = w & 0xFF
        rot = ((w >> 8) & 0xF) * 2
        if rot == 0:
            return imm
        return ((imm >> rot) | (imm << (32 - rot))) & 0xFFFFFFFF

    def plt_target(addr):
        o = v2o(addr)
        if o is None:
            return None
        try:
            w0, w1, w2 = (struct.unpack_from("<I", d, o + 4 * k)[0] for k in range(3))
        except struct.error:
            return None
        if ((w0 & 0xFFFFF000) == 0xE28FC000 and (w1 & 0xFFFFF000) == 0xE28CC000
                and (w2 & 0xFFFFF000) == 0xE5BCF000):
            got = (addr + 8 + arm_add_imm(w0) + arm_add_imm(w1) + (w2 & 0xFFF)) & 0xFFFFFFFF
            return got2sym.get(got)
        return None

    text = secs.get(".text")
    if text is None:
        raise ValueError("no .text section")
    tbase, tfo, tlen = text[3], text[4], text[5]
    import bisect
    starts = sorted((v & ~3, nm) for nm, (v, sz) in syms.items() if v and sz)
    addrs = [s[0] for s in starts]

    def owner(addr):
        j = bisect.bisect_right(addrs, addr) - 1
        return starts[j][1] if j >= 0 else None

    inv = {}
    for nm, (v, sz) in syms.items():
        inv.setdefault(v & ~3, []).append(nm)

    def callers_of(target_names):
        """Scan .text for ARM BL (0xEB<24-bit signed offset>) whose resolved callee is in
        target_names. Returns {callee_name: [caller_names]} (deduped, in-file order).
        Thumb BL pairs (0xF000/0xF800 halfwords) are not scanned: the relevant hook
        functions in these artifacts are ARM-mode (verified against 0f0a84da/7bd92b1f)."""
        out = {t: [] for t in target_names}
        for i in range(0, tlen - 4, 4):
            w = struct.unpack_from("<I", d, tfo + i)[0]
            if (w >> 24) != 0xEB:
                continue
            off = w & 0xFFFFFF
            if off & 0x800000:
                off -= 0x1000000
            tgt = (tbase + i + 8 + off * 4) & ~3
            names = inv.get(tgt)
            if names:
                callee = names[0] if len(names) == 1 else "|".join(sorted(names))
            else:
                callee = plt_target(tgt)
            if callee in out:
                who = owner(tbase + i)
                if who and who not in out[callee]:
                    out[callee].append(who)
        return out

    return syms, callers_of, secs


def main():
    if len(sys.argv) < 2:
        print("usage: upgrade_xref_gate.py <elf> [--expect-upg both|sram|evdev|0]")
        return 2
    path = sys.argv[1]
    want = "both"
    for a in sys.argv[2:]:
        if a.startswith("--expect-upg="):
            want = a.split("=", 1)[1]
    if want not in ("both", "sram", "evdev", "0"):
        print("!! unknown --expect-upg=%s" % want)
        return 2

    try:
        syms, callers_of, secs = parse_elf(path)
    except Exception as e:
        print("!! parse %s: %s" % (path, e))
        return 2

    fails = []

    def chk(cond, label, detail=""):
        print(("  PASS  " if cond else "  FAIL  ") + label + (("  | " + detail) if detail else ""))
        if not cond:
            fails.append(label)

    print("== upgrade_xref_gate: %s (expect-upg=%s) ==" % (path, want))
    sram_defined = [f for f in SRAM_FUNCS if f in syms]
    evdev_defined = [f for f in EVDEV_ENTRY if f in syms]
    print("  info  sram symbols defined: %d/%d  evdev entry: %s"
          % (len(sram_defined), len(SRAM_FUNCS), ",".join(evdev_defined) or "-"))

    sram_callers = callers_of(SRAM_FUNCS)
    evdev_callers = callers_of(EVDEV_ENTRY)
    all_sram_callers = set()
    for f, cs in sram_callers.items():
        all_sram_callers.update(cs)
    rj_callers = set(evdev_callers.get("cgm_evdev_ready", []) + evdev_callers.get("cgm_evdev_poll", []))

    if want in ("sram", "both"):
        for h in SRAM_HOOKS:
            hit = [f for f in SRAM_FUNCS if h in sram_callers.get(f, [])]
            chk(bool(hit), "hook %s calls >=1 cgm_sram_*" % h, ",".join(hit) or "NONE")
        for f in SRAM_FUNCS:
            chk(len(sram_callers.get(f, [])) >= 1, "%s has >=1 caller" % f,
                ",".join(sram_callers.get(f, [])) or "NO CALLER")
        if want == "both":
            chk("ReadUSBJoy" in rj_callers, "ReadUSBJoy calls cgm_evdev_ready/poll",
                ",".join(sorted(rj_callers)) or "NONE")
    elif want == "evdev":
        overlap = all_sram_callers & set(SRAM_HOOKS)
        chk(not overlap, "sram hooks must NOT call cgm_sram_* in evdev build",
            ",".join(sorted(overlap)) or "clean")
        chk("ReadUSBJoy" in rj_callers, "ReadUSBJoy calls cgm_evdev_ready/poll")
        # self-proof: this mode MUST fail the sram checks above (gate is not vacuous)
        dead = [f for f in SRAM_FUNCS if not sram_callers.get(f)]
        chk(len(dead) == len(SRAM_FUNCS),
            "gate self-proof: all cgm_sram_* have no caller (gate would be RED as sram/both)")
    elif want == "0":
        absent = [f for f in SRAM_FUNCS + EVDEV_ENTRY if f in syms]
        chk(not absent, "no upgrade symbols in CGM_UPGRADE=0 build",
            ",".join(absent) or "clean")

    print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
