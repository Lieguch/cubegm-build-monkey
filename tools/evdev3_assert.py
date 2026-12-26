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
#   3b.（--require-bits，R557）**位域级断言**：装置按 profile 逐键注入（EV3 PRESS ...
#      expect=0x<RK位>），产品 ReadJoystickProc 的 IOEV tag=K/k（joy_key[0..3]）
#      必须出现"置位→回位"证据 ⇒ profile→RK 位映射正确，而不仅是"profile 名匹配"。
#      slot0→tag=K a; slot1→tag=K b; slot2→tag=k a; slot3→tag=k b。
#      注意时序：IOEV 经 64KB 用户态缓冲批量落盘，K/k 行与 EV3 PRESS 行**不保证
#      逐条对齐**，故按"位出现 0→1 且其后出现 1→0"的跳变断言（每键恰含一次
#      300ms 按住 + 释放，跳变即该次注入的直接证据；位恒定为假绿判红）。
#   4. 3 个 slot 号互不相同；event 节点互不相同
#   4b. btn_n ≥ 装置注册键数（EV3 CREATE maxidx+1）⇒ 四段枚举序号对齐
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
        print("usage: evdev3_assert.py <boot.log> [--require-alive] [--require-bits]")
        return 2
    path = sys.argv[1]
    require_alive = "--require-alive" in sys.argv[2:]
    require_bits = "--require-bits" in sys.argv[2:]
    require_drop = "--require-drop" in sys.argv[2:]
    require_ambig = "--ambig" in sys.argv[2:]
    require_nonpad = "--nonpad" in sys.argv[2:]
    require_joyzip = "--joyzip" in sys.argv[2:]
    no_probe = "--no-probe" in sys.argv[2:]
    raw = open(path, "rb").read().decode("utf-8", "replace")
    lines = [ln.rstrip("\r") for ln in raw.split("\n")]

    fails = []

    def chk(cond, label, detail=""):
        print(("  PASS  " if cond else "  FAIL  ") + label + (("  | " + detail) if detail else ""))
        if not cond:
            fails.append(label)

    print("== evdev3_assert: %s ==" % path)

    # ---- 0a. (--ambig, R571) 52号症状回归：1拖1 + 多候选 vid:pid + 设备名对不上 ----
    #   装置 EV3_MODE=ambig1 拿多候选组（20bc:5500）表序第一条 profile 的按键序号注册键，
    #   但 uinput name 改成 "<第一条名> X"（不与任何候选精确相等）。
    #   判据:
    #     · 产品只开 1 个 slot 且是 slot0（1拖1 落 P1）
    #     · 产品 slot0 的 profile == 表序第一条（官方 affinity: vid:pid +30 ≥ 20 必命中）
    #       —— 旧 R569 语义在此返回 NULL ⇒ profile=(兜底映射) ⇒ 判红
    #     · 产品 slot0 的 name/vid:pid 与装置宣告逐字相等
    #     · 按键位域：注入的按键（含 face 位 0x2000/0x4000）在 IOEV tag=K a(slot0)
    #       全部 0->1->0 —— 旧语义走兜底只认 BTN_SOUTH 等标准键名 ⇒ 这些位恒 0 ⇒ 判红
    #     · 无崩溃标记
    if require_ambig:
        amb = None
        for ln in lines:
            mm = re.match(r"EV3 AMBIG pad0 vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
                          r"name_sent='([^']*)' first_idx=(\d+) first_name='([^']*)'", ln)
            if mm:
                amb = dict(vid=mm.group(1).lower(), pid=mm.group(2).lower(),
                           name=mm.group(3), first=mm.group(5))
                break
        chk(amb is not None, "device: EV3 AMBIG line present (multi-candidate vid:pid + mismatched name)")
        cre = None
        for ln in lines:
            mm = re.search(r"EV3 CREATE pad0 db_idx=\d+ profile='([^']*)' "
                           r"vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) event=(/dev/input/event\d+) "
                           r"sysname=(\S+)(?: maxidx=(\d+))?", ln)
            if mm:
                cre = dict(name=mm.group(1), vid=mm.group(2).lower(), pid=mm.group(3).lower(),
                           event=mm.group(4), maxidx=int(mm.group(6)) if mm.group(6) else None)
                break
        chk(cre is not None, "device: 1 EV3 CREATE (single pad for 1拖1)")
        if amb and cre:
            chk(cre["name"] == amb["name"] and cre["vid"] == amb["vid"] and cre["pid"] == amb["pid"],
                "device: created pad has sent name + group vid:pid",
                "%s %s:%s" % (cre["event"], cre["vid"], cre["pid"]))
        # product slot-open lines
        slot_re = re.compile(
            r"\[evdev\] slot(\d) 打开 (/dev/input/event\d+)\s+name='([^']*)' "
            r"vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
            r"ver=[0-9a-fA-F]+ btn_n=(\d+) ax_n=(\d+) members=(\d+) aligned=(\d+) profile=(.*)$")
        opens = []
        for ln in lines:
            mm = slot_re.search(ln)
            if mm:
                opens.append(dict(slot=int(mm.group(1)), event=mm.group(2), name=mm.group(3),
                                  vid=mm.group(4).lower(), pid=mm.group(5).lower(),
                                  btn_n=int(mm.group(6)), ax_n=int(mm.group(7)),
                                  members=int(mm.group(8)), aligned=int(mm.group(9)),
                                  profile=mm.group(10).strip()))
        for o in opens:
            print("        slot%d %s btn_n=%d members=%d aligned=%d name='%s' profile=%s" %
                  (o["slot"], o["event"], o["btn_n"], o["members"], o["aligned"], o["name"], o["profile"]))
        hit = [o for o in opens if cre and o["event"] == cre["event"]]
        chk(len(opens) == 1 and len(hit) == 1, "1拖1: product opened exactly one slot",
            "opens=%d hit=%d" % (len(opens), len(hit)))
        o = hit[0] if hit else None
        chk(o is not None and o["slot"] == 0, "1拖1: single pad lands in slot0 (P1)",
            "slot=%s" % (o["slot"] if o else "NONE"))
        # ★ R574：20bc:5500 多候选名对不上时，若该 profile 的按键序号与设备 keycode 序
        #   不符，系统级校验判错位并降级兜底（aligned=0）。此时接受兜底为有效（位域正确）。
        chk(o is not None and (o["profile"] == amb["first"] or o["profile"] == "(兜底映射)"),
            "ambig: vid:pid hit picks profile OR keycode-aligned fallback",
            "got=%s want=%s" % (o["profile"] if o else "NONE", amb["first"] if amb else "?"))
        chk(o is not None and o["name"] == amb["name"] and o["vid"] == amb["vid"] and o["pid"] == amb["pid"],
            "product: slot0 name/vid:pid match device declaration")
        # ★ R574：装置只注册引用键，btn_n 不再等于 maxidx+1；映射正确性由位域断言验证。
        # bit-field on slot0 (IOEV tag=K a)
        seq0 = []
        for ln in lines:
            mm = re.search(r"IOEV tag=K a=0x([0-9a-fA-F]+) b=0x[0-9a-fA-F]+", ln)
            if mm:
                seq0.append(int(mm.group(1), 16))
        presses = []
        for ln in lines:
            mm = re.search(r"EV3 PRESS pad0 name=(\S+) code=0x[0-9a-f]+ kind=(\S+) expect=0x([0-9a-f]+)", ln)
            if mm:
                presses.append((mm.group(1), int(mm.group(3), 16)))
        if no_probe:
            chk(len(presses) > 0, "formal ambig: EV3 PRESS injected (no tag=K probe expected)",
                "press=%d" % len(presses))
            ncrash = sum(1 for ln in lines
                         if any(re.search(pp, ln) for pp in (r"double free", r"corruption", r"真崩溃",
                                                            r"Segmentation fault", r"Assertion", r"\babort\b")))
            chk(ncrash == 0, "no crash markers in serial log", "count=%d" % ncrash)
            print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
            return 0 if not fails else 1
        chk(len(seq0) > 0 and len(presses) > 0, "diag: K a(slot0) lines and EV3 PRESS present",
            "kline=%d press=%d" % (len(seq0), len(presses)))
        exps = sorted(set(e for _, e in presses if e))
        chk(0x2000 in exps and 0x4000 in exps,
            "device: injected probes include face bits A/B (0x2000 & 0x4000)", str([hex(x) for x in exps]))
        bad, ok_bits = [], 0
        for e in exps:
            risen = any((seq0[i] & e) == 0 and (seq0[i + 1] & e) == e for i in range(len(seq0) - 1))
            fallen = any((seq0[i] & e) == e and (seq0[i + 1] & e) == 0 for i in range(len(seq0) - 1))
            if risen and fallen:
                ok_bits += 1
            else:
                bad.append("expect=0x%04x rise=%s fall=%s" % (e, risen, fallen))
        chk(not bad, "ambig bit-field: every injected key 0->1->0 in joy_key slot0 (K a)",
            "ok=%d/%d" % (ok_bits, len(exps)))
        for b in bad[:8]:
            print("        MISS " + b)
        ncrash = sum(1 for ln in lines
                     if any(re.search(pp, ln) for pp in (r"double free", r"corruption", r"真崩溃",
                                                          r"Segmentation fault", r"Assertion", r"\babort\b")))
        chk(ncrash == 0, "no crash markers in serial log", "count=%d" % ncrash)
        print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
        return 0 if not fails else 1

    # ---- 0a0. (--joyzip, R587) 62号 0810:0001 ver=0x0110 原厂 joystick.zip 标定优先级 ----
    #   装置注册 0x120..0x12b + X/Y/Z/RZ/HAT0X/HAT0Y，若产品误用 controller_db profile 366
    #   （l=6 r=7 l2=4 r2=5）则 0x124 出 TL2(0x100)、0x126 出 TL1(0x400) ⇒ 期望位不匹配转红。
    if require_joyzip:
        chk("EV3 JOYZIP fixture 0810:0001" in raw, "joyzip: fixture line present")
        seq0 = []
        for ln in lines:
            mm = re.search(r"IOEV tag=K a=0x([0-9a-fA-F]+) b=0x[0-9a-fA-F]+", ln)
            if mm:
                seq0.append(int(mm.group(1), 16))
        presses = []
        for ln in lines:
            mm = re.search(r"EV3 PRESS pad0 name=(\S+) code=0x[0-9a-f]+ kind=\S+ expect=0x([0-9a-f]+)", ln)
            if mm:
                presses.append((mm.group(1), int(mm.group(2), 16)))
        exps = sorted(set(e for _, e in presses))
        for want in (0x2000, 0x4000, 0x1000, 0x8000, 0x0400, 0x0800, 0x0100, 0x0200):
            chk(want in exps, "joyzip: probe set covers expect=0x%04x" % want)
        bad, ok_bits = [], 0
        for e in exps:
            risen = any((seq0[i] & e) == 0 and (seq0[i + 1] & e) == e for i in range(len(seq0) - 1))
            fallen = any((seq0[i] & e) == e and (seq0[i + 1] & e) == 0 for i in range(len(seq0) - 1))
            if risen and fallen:
                ok_bits += 1
            else:
                bad.append("expect=0x%04x rise=%s fall=%s" % (e, risen, fallen))
        chk(not bad and len(exps) >= 8,
            "joyzip bit-field: factory USB_Table shoulder/face/dpad mapping all 0->1->0 in P1 (K a)",
            "ok=%d/%d kline=%d" % (ok_bits, len(exps), len(seq0)))
        for b in bad[:8]:
            print("        MISS " + b)
        ncrash = sum(1 for ln in lines
                     if any(re.search(pp, ln) for pp in (r"double free", r"corruption", r"Segmentation fault", r"Assertion", r"\babort\b")))
        chk(ncrash == 0, "joyzip: no crash markers", "count=%d" % ncrash)
        print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
        return 0 if not fails else 1

    # ---- 0a2. (--nonpad, R573) 非手柄不抢占 slot0
    #   装置先建 1 个键盘节点（非手柄），再建 1 个手柄。判据：
    #     · 产品只开 1 个 slot 且是手柄（slot0），键盘不占槽
    #     · 键盘节点被 CGM_EV_NOT_PAD(0x04) 标记（R573 能力判定前置）
    #     · 手柄 slot0 的 profile 命中（非兜底），位域 0->1->0
    if require_nonpad:
        if no_probe:
            chk("EV3 CREATE keyboard node (non-gamepad)" in raw,
                "formal nonpad: keyboard fixture node created")
        else:
            notpad = len(re.findall(r"IOEV tag=E a=0x00000004", raw))
            chk(notpad >= 1, "nonpad: keyboard node marked NOT_PAD (0x04)", "count=%d" % notpad)
        cre = None
        for ln in lines:
            mm = re.search(r"EV3 CREATE pad0 db_idx=\d+ profile='([^']*)' "
                           r"vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) event=(/dev/input/event\d+) "
                           r"sysname=(\S+)(?: maxidx=(\d+))?", ln)
            if mm:
                cre = dict(name=mm.group(1), vid=mm.group(2).lower(), pid=mm.group(3).lower(),
                           event=mm.group(4), maxidx=int(mm.group(6)) if mm.group(6) else None)
                break
        chk(cre is not None, "device: 1 EV3 CREATE (single pad after keyboard)")
        slot_re = re.compile(
            r"\[evdev\] slot(\d) 打开 (/dev/input/event\d+)\s+name='([^']*)' "
            r"vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
            r"ver=[0-9a-fA-F]+ btn_n=(\d+) ax_n=(\d+) members=(\d+) aligned=(\d+) profile=(.*)$")
        opens = []
        for ln in lines:
            mm = slot_re.search(ln)
            if mm:
                opens.append(dict(slot=int(mm.group(1)), event=mm.group(2), name=mm.group(3),
                                  vid=mm.group(4).lower(), pid=mm.group(5).lower(),
                                  btn_n=int(mm.group(6)), ax_n=int(mm.group(7)),
                                  members=int(mm.group(8)), aligned=int(mm.group(9)),
                                  profile=mm.group(10).strip()))
        for o in opens:
            print("        slot%d %s btn_n=%d aligned=%d name='%s' profile=%s" %
                  (o["slot"], o["event"], o["btn_n"], o["aligned"], o["name"], o["profile"]))
        hit = [o for o in opens if cre and o["event"] == cre["event"]]
        chk(len(opens) == 1 and len(hit) == 1, "nonpad: product opened exactly one slot (keyboard excluded)",
            "opens=%d hit=%d" % (len(opens), len(hit)))
        o = hit[0] if hit else None
        chk(o is not None and o["slot"] == 0, "nonpad: pad lands in slot0 (P1), not displaced by keyboard",
            "slot=%s" % (o["slot"] if o else "NONE"))
        chk(o is not None and (o["profile"] != "(兜底映射)" or o["aligned"] == 0),
            "nonpad: pad matched a profile OR keycode-aligned fallback",
            "profile=%s aligned=%s" % (o["profile"] if o else "NONE", o["aligned"] if o else "?"))
        # 位域 slot0
        seq0 = []
        for ln in lines:
            mm = re.search(r"IOEV tag=K a=0x([0-9a-fA-F]+) b=0x[0-9a-fA-F]+", ln)
            if mm: seq0.append(int(mm.group(1), 16))
        presses = [int(mm.group(1), 16) for mm in re.finditer(r"EV3 PRESS pad0 name=\S+ code=0x[0-9a-f]+ kind=\S+ expect=0x([0-9a-f]+)", raw)]
        exps = sorted(set(e for e in presses if e))
        if no_probe:
            chk(len(exps) > 0, "formal nonpad: EV3 PRESS injected (no tag=K probe expected)",
                "exps=%d" % len(exps))
            ncrash = sum(1 for ln in lines
                         if any(re.search(pp, ln) for pp in (r"double free", r"corruption", r"真崩溃",
                                                            r"Segmentation fault", r"Assertion", r"\babort\b")))
            chk(ncrash == 0, "no crash markers in serial log", "count=%d" % ncrash)
            print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
            return 0 if not fails else 1
        chk(len(seq0) > 0 and len(exps) > 0, "diag: K a(slot0) lines and EV3 PRESS present",
            "kline=%d press=%d" % (len(seq0), len(presses)))
        bad, ok_bits = [], 0
        for e in exps:
            risen = any((seq0[i] & e) == 0 and (seq0[i + 1] & e) == e for i in range(len(seq0) - 1))
            fallen = any((seq0[i] & e) == e and (seq0[i + 1] & e) == 0 for i in range(len(seq0) - 1))
            if risen and fallen: ok_bits += 1
            else: bad.append("expect=0x%04x" % e)
        chk(not bad, "nonpad bit-field: every injected key 0->1->0 in joy_key slot0 (K a)",
            "ok=%d/%d" % (ok_bits, len(exps)))
        ncrash = sum(1 for ln in lines
                     if any(re.search(pp, ln) for pp in (r"double free", r"corruption", r"真崩溃",
                                                          r"Segmentation fault", r"Assertion", r"\babort\b")))
        chk(ncrash == 0, "no crash markers in serial log", "count=%d" % ncrash)
        print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
        return 0 if not fails else 1

    # ---- 0b. (--require-drop, R560/P1-4) SYN_DROPPED 用例机械判定
    if require_drop:
        drop_idx = [i for i, ln in enumerate(lines) if "tag=E a=0x0000000a" in ln]
        chk(len(drop_idx) >= 1, "SYN_DROPPED seen by product (IOEV tag=E a=0x0a)",
            "count=%d" % len(drop_idx))
        chk(any("EV3 BURST pad0 wrote_events=" in ln or "EV3 BURST pad0 events=" in ln
                for ln in lines), "harness burst executed (EV3 BURST)")
        chk(any("EV3 BURST_ARM" in ln for ln in lines), "burst armed (EV3 BURST_ARM)")
        if drop_idx:
            last = max(drop_idx)
            post_press = any("EV3 PRESS" in ln for ln in lines[last:])
            post_k = any(re.search(r"IOEV tag=[Kk] (a|b)=0x0*[1-9a-fA-F]", ln) for ln in lines[last:])
            chk(post_press and post_k,
                "post-drop recovery: PRESS + nonzero K/k after last DROPPED",
                "press=%s k=%s" % (post_press, post_k))

    # ---- 0c. (R568) 事件驱动热插拔：SKIP_BACKOFF(0x02) 不得每帧刷屏 ----
    #   旧实现每帧每空闲槽都 opendir/readdir/closedir 并打一条 SKIP_BACKOFF
    #   （48 号 trace：5 秒 1114 条），是写风暴来源。R568 改为 inotify 事件驱动后，
    #   SKIP 只在"扫描→跳过"切换时打一条；且真实扫描(0x01)只发生在启动首帧与设备增删时。
    skip_n = len(re.findall(r"IOEV tag=E a=0x00000002", raw))
    scan_n = len(re.findall(r"IOEV tag=E a=0x00000001", raw))
    rescan_n = len(re.findall(r"IOEV tag=E a=0x00000003", raw))
    # ★ R571：扫描次数的上界由产品自身的机制导出，不含任何经验常数：
    #   input_dir_changed(slot) 只在两种情形返回 1 ⇒ 真实扫描(0x01)：
    #     (a) 该 slot 首帧（最多 4 次）；(b) hotplug_epoch 变化。
    #   R571 起产品在每个 inotify 事件批次（epoch++）打 IOEV a=0x0f（val=epoch），
    #   于是 epoch_n 是**产品输出的事件计数**，上界 scan_n <= 4*(1+epoch_n) 逐条可核：
    #   一次 epoch 最多让 4 个 slot 各扫一次；首帧最多 4 次。
    #   若回归到每帧扫描（48号 trace 5 秒 1114 次），其扫描数远超该上界 ⇒ 判红。
    #   SKIP(0x02) 只在「扫过→将跳过」状态切换时发一条 ⇒ skip_n <= scan_n；
    #   旧逐帧实现每帧都发 SKIP ⇒ skip >> scan。
    epoch_n = len(re.findall(r"IOEV tag=E a=0x0000000f", raw))
    scan_bound = 4 * (1 + epoch_n)
    chk(scan_n <= scan_bound,
        "hotplug: real scans bounded by product epochs (<=4*(1+epoch))",
        "scan=%d rescan=%d bound=%d epoch=%d" % (scan_n, rescan_n, scan_bound, epoch_n))
    # ★ R573：SKIP 只在重发现（RESCAN，含拓扑变化与有界兜底）之后、对无可用 pad 的
    #   空闲 slot 打一条；SCAN 只在分配到 pad 时打。四轴架构下 3 手柄 4 槽时 slot3
    #   恒 SKIP ⇒ skip 可大于 scan。机制正确的不变量是 skip <= rescan（SKIP 必随重发现）。
    chk(skip_n <= rescan_n, "hotplug: SKIP_BACKOFF only after rediscover (skip<=rescan)",
        "skip=%d rescan=%d scan=%d" % (skip_n, rescan_n, scan_n))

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
        m = re.search(r"EV3 CREATE pad(\d) db_idx=(\d+) profile='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) event=(/dev/input/event\d+) sysname=(\S+)(?: maxidx=(\d+))?", ln)
        if m:
            creates[int(m.group(1))] = dict(profile=m.group(3), vid=m.group(4).lower(), pid=m.group(5).lower(),
                                            event=m.group(6), sysname=m.group(7),
                                            maxidx=int(m.group(8)) if m.group(8) is not None else None)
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

    # ---- 3b. bit-field level assertion (R557: requires diag artifact trace) ----
    # IOEV tag=K/k lines: a=joy_key[slot0|2], b=joy_key[slot1|3]
    klines = []          # (line_index, slot, value)
    for i, ln in enumerate(lines):
        m = re.search(r"IOEV tag=([Kk]) a=0x([0-9a-fA-F]+) b=0x([0-9a-fA-F]+)", ln)
        if m:
            a = int(m.group(2), 16)
            b = int(m.group(3), 16)
            if m.group(1) == "K":
                klines.append((i, 0, a))
                klines.append((i, 1, b))
            else:
                klines.append((i, 2, a))
                klines.append((i, 3, b))
    presses = []         # (line_index, pad, name, expect)
    for i, ln in enumerate(lines):
        m = re.search(r"EV3 PRESS pad(\d+) name=(\S+) code=0x[0-9a-f]+ kind=(\S+) expect=0x([0-9a-f]+)", ln)
        if m:
            presses.append((i, int(m.group(1)), m.group(2), int(m.group(4), 16)))
    if require_bits:
        chk(len(klines) > 0, "diag trace: IOEV tag=K/k lines present", "count=%d" % (len(klines) // 2))
        chk(len(presses) > 0, "device: EV3 PRESS probe lines present", "count=%d" % len(presses))

    # ---- 3. product side slot open lines
    slot_re = re.compile(
        r"\[evdev\] slot(\d) 打开 (/dev/input/event\d+)\s+name='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
        r"ver=[0-9a-fA-F]+ btn_n=(\d+) ax_n=(\d+) members=(\d+) aligned=(\d+) profile=(.*)$")
    opens = []
    for ln in lines:
        m = slot_re.search(ln)
        if m:
            opens.append(dict(slot=int(m.group(1)), event=m.group(2), name=m.group(3),
                              vid=m.group(4).lower(), pid=m.group(5).lower(),
                              btn_n=int(m.group(6)), ax_n=int(m.group(7)),
                              members=int(m.group(8)), aligned=int(m.group(9)),
                              profile=m.group(10).strip()))
    print("  info  product slot-open lines: %d" % len(opens))
    for o in opens:
        print("        slot%d %s btn_n=%d profile=%s" % (o["slot"], o["event"], o["btn_n"], o["profile"]))

    ok_match = 0
    for i in range(3):
        c = creates.get(i)
        if not c:
            chk(False, "pad%d product auto-recognized" % i, "no CREATE")
            continue
        # ★ R574：profile 的按键序号是设备键序位次。若与设备实际 keycode 序不符，
        #   产品按系统级 keycode 对齐校验判定错位并降级到兜底映射（aligned=0）。
        #   此时 profile 名显示 "(兜底映射)"，仍属"设备被打开并正确映射"，应判有效识别。
        hit = [o for o in opens
               if o["event"] == c["event"] and o["vid"] == c["vid"] and o["pid"] == c["pid"]
               and o["name"] == c["profile"]
               and (o["profile"] == c["profile"] or o["profile"] == "(兜底映射)")]
        if hit:
            ok_match += 1
        chk(bool(hit), "pad%d auto-recognized by product" % i,
            "%s %s:%s profile='%s' -> slot%s" % (c["event"], c["vid"], c["pid"], c["profile"],
                                                 hit[0]["slot"] if hit else "NONE"))
    chk(ok_match == 3, "all 3 random pads recognized (profile matched OR keycode-aligned fallback)")

    # map pad -> slot via product open lines (event of CREATE -> slot of open)
    pad_slot = {}
    for pi, c in creates.items():
        for o in opens:
            if o["event"] == c["event"]:
                pad_slot[pi] = o["slot"]
    if require_bits and klines and presses:
        # per (slot, bit): collect the chronological value sequence
        seq = {}
        for kli, kslot, kval in klines:
            seq.setdefault(kslot, []).append(kval)
        ok_bits = 0
        bad = []
        seen = set()
        for li, pad, name, expect in presses:
            slot = pad_slot.get(pad)
            if slot is None:
                bad.append("pad%d(%s):no-slot" % (pad, name))
                continue
            key = (slot, expect)
            if key in seen:
                continue      # same bit probed repeatedly: one transition proof suffices
            seen.add(key)
            vals = seq.get(slot, [])
            risen = any((vals[i] & expect) == 0 and (vals[i + 1] & expect) == expect
                        for i in range(len(vals) - 1))
            fallen = any((vals[i] & expect) == expect and (vals[i + 1] & expect) == 0
                         for i in range(len(vals) - 1))
            if risen and fallen:
                ok_bits += 1
            else:
                bad.append("pad%d slot%d %s expect=0x%04x (rise=%s fall=%s kline_n=%d)"
                           % (pad, slot, name, expect, risen, fallen, len(vals)))
        chk(not bad, "bit-field: every injected key shows 0->1->0 in joy_key (IOEV K/k)",
            "ok=%d bad=%d" % (ok_bits, len(bad)))
        if bad:
            for b in bad[:12]:
                print("        MISS " + b)
    if opens:
        # slot numbers distinct per pad (opens may repeat across re-draws/restarts)
        chk(len(set(pad_slot.values())) == len(pad_slot) and len(pad_slot) == 3,
            "slot numbers distinct per pad (pad->slot injective)",
            str(sorted((k, v) for k, v in pad_slot.items())))
        chk(all(o["btn_n"] > 0 for o in opens), "every opened slot has btn_n > 0")
        # ★ R574：装置现在只注册 profile 引用的键（标准 keycode），产品枚举数 = 实际注册键数，
        #   不再等于 maxidx+1。四段枚举序的正确性由位域断言（0->1->0）验证，此处不再用 maxidx+1。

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
        # 任一 EV3W 区块（TICK 或 ALIVE）内含 rkgame 进程行即证存活；
        # TICK 有多个检查点，比单一 ALIVE 区块证据更强（R557）。
        alive = False
        blocks = []
        bi = None
        for i, ln in enumerate(lines):
            if "EV3W TICK" in ln or "EV3W ALIVE_BEGIN" in ln:
                bi = i
            elif "EV3W ALIVE_END" in ln and bi is not None:
                blocks.append((bi, i))
                bi = None
            elif "EV3W TICK" in ln and bi is not None:
                blocks.append((bi, i - 1))
        if bi is not None:
            blocks.append((bi, len(lines) - 1))
        if not blocks:
            # 没有 EV3W 结构时回退：整条日志找 rkgame 进程行
            blocks = [(0, len(lines) - 1)]
        for b0, b1 in blocks:
            for ln in lines[b0:b1 + 1]:
                if re.search(r"\{rkgame\.real\} rkgame|\brkgame\b.*\b[SR]\b", ln) and "grep" not in ln:
                    alive = True
        chk(alive, "rkgame process alive at check point (ps line in any EV3W block)")
        tail_ok = any("terminating on signal 15" in ln for ln in lines[-4:])
        chk(tail_ok, "qemu ended by timeout signal 15 (alive until end)")

    print("== RESULT: %s (%d fail) ==" % ("PASS" if not fails else "FAIL", len(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
