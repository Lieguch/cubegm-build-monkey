#!/usr/bin/env python3
# evdev3_assert.py —— 从 QEMU 串口日志机械判定「启动链 + 3 组随机手柄 evdev 自动识别」
#
# 判据（全部逐字来自日志，不读任何进程内状态）：
#   1. 启动链骨架：rkgame v1.42 / open driver.so sucess / open drm! / root_path:/mnt/sdcard
#      + `[evdev] db 载入 426 条 profile`
#   2. 装置侧：EV3 PICK 给出 3 条**互不相同**的 profile（vid:pid 与 name 都不同）；
#      EV3 CREATE pad0..2 各自宣告 profile / vid:pid / /dev/input/eventN
#   3. 产品侧：每个 eventN 恰有一条 `[evdev] slotN 打开 <eventN>  name='<name>'
#      vid:pid=<vid:pid> ... profile=<profile>`，name/vid:pid/profile 与装置宣告**逐字相等**
#      ⇒ 3 台不同手柄被复刻 rkgame 的 evdev 主通道自动识别（不是兜底映射）
#   4. 3 个 slot 号互不相同；event 节点互不相同
#   5. 崩溃标记（double free / corruption / 真崩溃 / Segmentation / Assertion / abort）计数 = 0
#   6. 可选 --require-alive：EV3W ALIVE_BEGIN..END 之间必须有一行 rkgame 进程（ps 输出）
#      且日志以 qemu timeout signal 15 结束（= 超时被杀，非崩溃退出）
#
# 用法: python3 tools/evdev3_assert.py <boot.log> [--require-alive]
# 退出码: 0 = 全过；1 = 有判据失败
import re
import sys


def main():
    if len(sys.argv) < 2:
        print("usage: evdev3_assert.py <boot.log> [--require-alive]")
        return 2
    path = sys.argv[1]
    require_alive = "--require-alive" in sys.argv[2:]
    raw = open(path, "rb").read().decode("utf-8", "replace")
    lines = [ln.rstrip("\r") for ln in raw.split("\n")]

    fails = []

    def chk(cond, label, detail=""):
        print(("  PASS  " if cond else "  FAIL  ") + label + (("  | " + detail) if detail else ""))
        if not cond:
            fails.append(label)

    print("== evdev3_assert: %s ==" % path)

    # ---- 1. boot chain skeleton
    for pat in (r"rkgame v1\.42", r"open driver\.so sucess", r"open drm!", r"root_path:/mnt/sdcard"):
        chk(any(re.search(pat, ln) for ln in lines), "bootchain /%s/" % pat)
    chk(any("[evdev] db 载入 426 条 profile" in ln for ln in lines),
        "product: evdev db 载入 426 条")

    # ---- 2. device side: PICK + CREATE
    picks = []
    creates = {}
    for ln in lines:
        m = re.search(r"EV3 PICK pad(\d) idx=(\d+) profile='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4})", ln)
        if m:
            picks.append((int(m.group(1)), int(m.group(2)), m.group(3), m.group(4).lower(), m.group(5).lower()))
        m = re.search(r"EV3 CREATE pad(\d) db_idx=(\d+) profile='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) event=(/dev/input/event\d+) sysname=(\S+)", ln)
        if m:
            creates[int(m.group(1))] = dict(profile=m.group(3), vid=m.group(4).lower(), pid=m.group(5).lower(),
                                            event=m.group(6), sysname=m.group(7))
    picks.sort()
    chk(len(picks) == 3 and [p[0] for p in picks] == [0, 1, 2], "device: 3 EV3 PICK (pad0..2)",
        "picks=%d" % len(picks))
    chk(len(creates) == 3, "device: 3 EV3 CREATE", "creates=%d" % len(creates))
    if len(picks) == 3:
        keys = set((p[3], p[4], p[2]) for p in picks)
        chk(len(keys) == 3, "device: 3 profiles mutually distinct (vid:pid+name)")
        for p in picks:
            print("        pad%d  %s:%s  %s" % (p[0], p[3], p[4], p[2]))
    chk(len(set(c["event"] for c in creates.values())) == 3 and len(creates) == 3,
        "device: 3 distinct event nodes",
        ",".join(sorted(c["event"] for c in creates.values())))

    # ---- 3. product side slot open lines
    slot_re = re.compile(
        r"\[evdev\] slot(\d) 打开 (/dev/input/event\d+)\s+name='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
        r"ver=[0-9a-fA-F]+ btn_n=(\d+) first_key=0x[0-9a-fA-F]+ profile=(.*)$")
    opens = []
    for ln in lines:
        m = slot_re.search(ln)
        if m:
            opens.append(dict(slot=int(m.group(1)), event=m.group(2), name=m.group(3),
                              vid=m.group(4).lower(), pid=m.group(5).lower(),
                              btn_n=int(m.group(6)), profile=m.group(7).strip()))
    print("  info  product slot-open lines: %d" % len(opens))
    for o in opens:
        print("        slot%d %s btn_n=%d profile=%s" % (o["slot"], o["event"], o["btn_n"], o["profile"]))

    ok_match = 0
    for i in range(3):
        c = creates.get(i)
        if not c:
            chk(False, "pad%d product auto-recognized" % i, "no CREATE")
            continue
        hit = [o for o in opens
               if o["event"] == c["event"] and o["vid"] == c["vid"] and o["pid"] == c["pid"]
               and o["name"] == c["profile"] and o["profile"] == c["profile"]]
        if hit:
            ok_match += 1
        chk(bool(hit), "pad%d auto-recognized by product" % i,
            "%s %s:%s profile='%s' -> slot%s" % (c["event"], c["vid"], c["pid"], c["profile"],
                                                 hit[0]["slot"] if hit else "NONE"))
    chk(ok_match == 3, "all 3 random pads recognized (profile matched, not fallback)")
    if opens:
        chk(len(set(o["slot"] for o in opens)) == len(opens), "slot numbers all distinct",
            str(sorted(o["slot"] for o in opens)))
        chk(all(o["btn_n"] > 0 for o in opens), "every opened slot has btn_n > 0")

    # ---- 4. crash markers
    crash_pats = [r"double free", r"corruption", r"真崩溃", r"Segmentation fault",
                  r"Assertion", r"\babort\b"]
    ncrash = 0
    for ln in lines:
        if any(re.search(p, ln) for p in crash_pats):
            ncrash += 1
    chk(ncrash == 0, "no crash markers in serial log", "count=%d" % ncrash)

    # ---- 5. liveness (optional)
    if require_alive:
        i0 = i1 = -1
        for i, ln in enumerate(lines):
            if "EV3W ALIVE_BEGIN" in ln:
                i0 = i
            if "EV3W ALIVE_END" in ln:
                i1 = i
        alive = False
        if i0 >= 0 and i1 > i0:
            for ln in lines[i0:i1]:
                if re.search(r"\{rkgame\.real\} rkgame|\brkgame\b.*\b[SR]\b", ln) and "grep" not in ln:
                    alive = True
        chk(alive, "rkgame process alive at check point (ps line present)")
        tail_ok = any("terminating on signal 15" in ln for ln in lines[-4:])
        chk(tail_ok, "qemu ended by timeout signal 15 (alive until end)")

    print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
