#!/usr/bin/env python3
"""R585~R587 探针判读器（修复跨校准 OR 合并与 0x1c80 误读缺陷）。
用法: python tools/read_r585_probes.py <trace.log>

R587 修复要点：
  1. keyb/absb 只在各自按每次校准周期（OPENED a=0x0006xxxx 或 0x1e01 版本行边界）分组，
     绝不把 slot0、slot1 的 word 按位 OR 成一个假合并位图；
  2. keyb 严格限定 `0x1c00 <= a < 0x1c20`（wq<32），absb 严格 `0x1c80 <= a < 0x1ca0`；
  3. 支持 R587 版本标识 b=0x587，以及缩略图探针 tag='T'、手柄轮询间隔停滞探针 tag='P'。
"""
import sys
import re
from collections import Counter

BTN = {0x100:'BTN_0/BTN_MISC',0x120:'BTN_JOYSTICK',0x130:'BTN_SOUTH',0x131:'BTN_EAST',0x132:'BTN_C',
       0x133:'BTN_NORTH',0x134:'BTN_WEST',0x135:'BTN_Z',0x136:'BTN_TL',0x137:'BTN_TR',0x138:'BTN_TL2',
       0x139:'BTN_TR2',0x13a:'BTN_SELECT',0x13b:'BTN_START',0x13c:'BTN_MODE',0x13d:'BTN_THUMBL',
       0x13e:'BTN_THUMBR',0x220:'BTN_DPAD_UP',0x221:'BTN_DPAD_DOWN',0x222:'BTN_DPAD_LEFT',0x223:'BTN_DPAD_RIGHT'}
ABS_ = {0:'ABS_X',1:'ABS_Y',2:'ABS_Z',3:'ABS_RX',4:'ABS_RY',5:'ABS_RZ',0x10:'ABS_HAT0X',0x11:'ABS_HAT0Y'}
RK = {0x0001:'SELECT',0x0008:'START',0x0010:'UP',0x0020:'RIGHT',0x0040:'DOWN',0x0080:'LEFT',
      0x0100:'TL2',0x0200:'TR2',0x0400:'TL1',0x0800:'TR1',0x1000:'X',0x2000:'A',0x4000:'B',0x8000:'Y'}

def rk_names(v):
    return [name for bit, name in sorted(RK.items()) if v & bit]

def code_name(c):
    if c in BTN: return BTN[c]
    if 0x100 <= c <= 0x10b: return f"BTN_{c-0x100}"
    if 0x120 <= c <= 0x12f: return f"BTN_JOYSTICK+{c-0x120}"
    return f"0x{c:x}({c})"

def words_to_codes(wmap):
    codes = []
    for wq, word in sorted(wmap.items()):
        for b in range(32):
            if (word >> b) & 1:
                codes.append(wq * 32 + b)
    return sorted(codes)

RX_LINE = re.compile(r'^\s*(\d+)\s+IOEV tag=(\S) a=0x([0-9a-fA-F]+) b=0x([0-9a-fA-F]+)')

def main(path):
    kev_vals = Counter(); n_menu = Counter(); jret = {}
    eviocg = {}; s_key = Counter(); k_rows = []; hat_snap = Counter()
    tags = Counter(); banner = None; build_ver = set()
    periods = []   # list of dict(keyb, absb, opened, prof, vidpid)
    cur = {'keyb': {}, 'absb': {}, 'opened': None, 'prof': None, 'vidpid': None}
    thumb = Counter(); poll_stall = []
    for line in open(path, 'r', errors='replace'):
        if banner is None and line.startswith('### build='):
            banner = line.strip()
        m = RX_LINE.match(line)
        if not m:
            continue
        t = int(m.group(1))
        tag, a, b = m.group(2), int(m.group(3), 16), int(m.group(4), 16)
        tags[tag] += 1
        if tag == 'T':
            kind = a >> 8
            thumb[('hit/miss/open', kind) if kind < 0xff else ('slow_ms', b)] += 1
            if kind == 0xff:
                thumb[('slow_ms_sum', 0)] += b
            continue
        if tag == 'P':
            poll_stall.append((t, a & 0xffff, b))
            continue
        if tag == 'K':
            k_rows.append((t, a, b)); continue
        if tag == 'N':
            n_menu[tuple(rk_names(a))] += 1; continue
        if tag == 'J':
            jret.setdefault(a, Counter())[tuple(rk_names(b))] += 1; continue
        if tag != 'E':
            continue
        if a == 0x1e01:
            build_ver.add(b)
            if cur['keyb'] or cur['opened'] is not None:
                periods.append(cur)
            cur = {'keyb': {}, 'absb': {}, 'opened': None, 'prof': None, 'vidpid': None}
        elif a == 0x0006 or a == 6:
            cur['opened'] = b
        elif a == 0x0d:
            cur['prof'] = b
        elif a == 0x0c:
            cur['vidpid'] = b
        elif 0x1b00 <= a < 0x1c00:
            typ = a & 0xff
            code = (b >> 16) & 0xffff
            val = b & 0xffff
            if val & 0x8000: val -= 0x10000
            if typ == 1 and val != 0:
                kev_vals[(code, val)] += 1
        elif 0x1c00 <= a < 0x1c20:
            wq = a - 0x1c00
            cur['keyb'][wq] = cur['keyb'].get(wq, 0) | b
        elif 0x1c80 <= a < 0x1ca0:
            wq = a - 0x1c80
            cur['absb'][wq] = cur['absb'].get(wq, 0) | b
        elif 0x1d00 <= a < 0x1e00:
            eviocg[a - 0x1d00] = b
        elif 0x1e00 <= a < 0x1e04:
            s_key[(a & 0xff, tuple(rk_names(b)))] += 1
        elif 0x1e80 <= a < 0x1f00:
            w = (a - 0x1e80) >> 8
            code = (a - 0x1e80) & 0xff
            v = b - (0x10000 if b & 0x8000 else 0)
            hat_snap[(w, code, v)] += 1
    if cur['keyb'] or cur['opened'] is not None:
        periods.append(cur)

    print("banner:", banner)
    print("构建标识 (a=0x1e01 b):", [hex(x) for x in sorted(build_ver)], " IOEV tags:", dict(tags))
    print("\n[各 slot 校准周期的真实能力位图（按周期分组，不跨 slot OR）]")
    for i, p in enumerate(periods):
        if not p['keyb'] and p['opened'] is None:
            continue
        codes = [code_name(c) for c in words_to_codes(p['keyb'])]
        absc = [(hex(c), ABS_.get(c, '')) for c in words_to_codes(p['absb']) if c < 0x40]
        ob = p['opened']
        print(f"  周期#{i}: OPENED slot={((ob>>16)&0xffff) if ob else '?'} btn_n={(ob & 0xff) if ob else '?'} "
              f"profile_idx={hex(p['prof']) if p['prof'] is not None else '?'} vidpid={hex(p['vidpid']) if p['vidpid'] else '?'}")
        print(f"    keyb ({len(codes)} keys): {codes}")
        print(f"    absb ({len(absc)} axes): {absc}")

    print("\n[事件流 KEYEVENT] 非零按下计数:")
    for (c, v), n in kev_vals.most_common():
        print(f"  {hex(c)} ({code_name(c)}) val={v}: {n}")
    print("\n[evdev s->key]:")
    for (slot, names), n in sorted(s_key.items()):
        print(f"  slot{slot} {list(names)}: {n}")
    print("\n[K 行 joy_key 非零组合 top]:")
    kc = Counter((tuple(rk_names(a)), tuple(rk_names(b))) for _, a, b in k_rows if a or b)
    for k, n in kc.most_common(20):
        print("  P1=", list(k[0]), " P2=", list(k[1]), ":", n)
    if thumb or poll_stall:
        print("\n[R587 卡顿/缩略图观测]:")
        print("  缩略图 T 探针:", dict(thumb.most_common(20)))
        print(f"  手柄轮询间隔 >100ms 事件数 (tag='P'): {len(poll_stall)}")
        for t, sl, dt in sorted(poll_stall, key=lambda x: -x[2])[:15]:
            print(f"    ts={t} slot{sl} 间隔 = {dt} ms")

if __name__ == '__main__':
    main(sys.argv[1])
