#!/usr/bin/env python3
"""R585 探针判读器：把 trace.log 里的无损探针直接解码成人读清单。
用法: python tools/read_r585_probes.py <trace.log>
判读要点（无需任何猜测）:
  1. 版本: IOEV tag=E a=0x00001e01 b=0x00000585 存在 => 跑的确实是 R585 构建。
  2. KEYEVENT(a=0x1b00|type): code=(b>>16)&0xffff, value=int16(b&0xffff) 无损。
     直接看各设备/类型下出现过哪些 code（BTN_* 0x130.. 与 KEY_* 分开统计）。
  3. 键位能力位图 a=0x14xx(discover) / 0x1c00|wq(slot 合并): 看 BTN_SOUTH..BTN_DPAD 是否存在。
  4. EVIOCGKEY 当前按下 a=0x1d00|wq: 看内核认为哪些键被按下（与事件流对照）。
  5. evdev 最终位域 a=0x1e00|slot 与 tag=K 行对照: 二者是否一致、各自出现了哪些 RK 位。
"""
import sys, re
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
    if c in BTN: return BTN[c]
    return f"0x{c:x}({c})"

def words_to_codes(wmap):
    codes = []
    for wq, word in wmap.items():
        for b in range(32):
            if (word >> b) & 1:
                codes.append(wq * 32 + b)
    return sorted(codes)

def main(path):
    kev = Counter(); kev_vals = Counter(); n_menu = Counter(); jret = {}
    keyb_probe = Counter(); kb_w = {}; slot_kb = {}; slot_abs = {}
    eviocg = {}; s_key = Counter(); k_rows = []; hat_snap = Counter()
    tags = Counter(); banner = None; r585 = False; t_first = t_last = None
    for line in open(path, 'r', errors='replace'):
        if banner is None and line.startswith('### build='):
            banner = line.strip()
        m = re.search(r'IOEV tag=(\S) a=0x([0-9a-fA-F]+) b=0x([0-9a-fA-F]+)', line)
        if not m:
            continue
        t = line.split()[0]
        if t.isdigit():
            ti = int(t); t_first = ti if t_first is None else min(t_first, ti)
            t_last = ti if t_last is None else max(t_last, ti)
        tag, a, b = m.group(1), int(m.group(2), 16), int(m.group(3), 16)
        tags[tag] += 1
        if tag == 'K':
            k_rows.append((line.split()[0], a, b))
            continue
        if tag == 'N':
            n_menu[tuple(rk_names(a))] += 1
            continue
        if tag == 'J':
            jret.setdefault(a, Counter())[tuple(rk_names(b))] += 1
            continue
        if tag != 'E':
            continue
        if a == 0x1e01 and (b == 0x585 or b == 0x586):
            r585 = True
        elif 0x1b00 <= a < 0x1c00:
            typ = a & 0xff
            code = (b >> 16) & 0xffff
            val = b & 0xffff
            if val & 0x8000:
                val -= 0x10000
            kev[(typ, code)] += 1
            if typ == 1 and val != 0:
                kev_vals[(code, val)] += 1
        elif 0x1400 <= a < 0x1480:
            kb_w.setdefault(a - 0x1400, 0)
            kb_w[a - 0x1400] |= b
        elif 0x1c00 <= a < 0x1c80:
            slot_kb.setdefault(a - 0x1c00, 0)
            slot_kb[a - 0x1c00] |= b
        elif 0x1c80 <= a < 0x1d00:
            slot_abs.setdefault(a - 0x1c80, 0)
            slot_abs[a - 0x1c80] |= b
        elif 0x1d00 <= a < 0x1e00:
            eviocg[a - 0x1d00] = b
        elif 0x1e00 <= a < 0x1e04:
            s_key[(a & 0xff, tuple(rk_names(b)))] += 1
        elif 0x1e80 <= a < 0x1f00:
            w = (a - 0x1e80) >> 8
            code = (a - 0x1e80) & 0xff
            v = b - (0x10000 if b & 0x8000 else 0)
            hat_snap[(w, code, v)] += 1
    print("banner:", banner)
    print("R585/R586 标记 (a=0x1e01):", r585, " IOEV tag 统计:", dict(tags), " 时间窗:", t_first, "..", t_last)
    print("\n[事件流 KEYEVENT] 非零按键按下计数（code=数值 名称）:")
    for (c, v), n in kev_vals.most_common():
        print(f"  {c} ({code_name(c)}) val={v}: {n}")
    print("  EV_KEY 按键按下码总数:", len(kev_vals), " 种类")
    types = Counter()
    for (typ, code), n in kev.items():
        types[typ] += n
    print("  事件流按 type 统计:", dict(types))
    print("  EV_ABS 非 hat 轴事件码:", sorted({c for (t, c) in kev if t == 3 and c not in (0x10, 0x11)}))
    print("  hat 事件 (type,code) 计数:", {code: n for (t, code), n in kev.items() if t == 3 and code in (0x10, 0x11)})
    print("\n[能力] discover keyb 非零字 -> 码:", [code_name(c) for c in words_to_codes(kb_w)])
    print("[能力] slot 合并 keyb 非零字 -> 码:", [code_name(c) for c in words_to_codes(slot_kb)])
    absc = words_to_codes(slot_abs)
    print("[能力] slot 合并 absb -> 轴码:", [(hex(c), ABS_.get(c, '')) for c in absc if c < 0x40])
    print("\n[内核当前态] EVIOCGKEY 最近按下位 -> 码:", [code_name(c) for c in words_to_codes(eviocg)])
    print("\n[evdev 最终位域 s->key (0x1e00|slot)]:")
    for (slot, names), n in sorted(s_key.items()):
        print(f"  slot{slot} {list(names)}: {n}")
    print("\n[K 行 joy_key_blob 0..1] 共", len(k_rows), "条，非零组合:")
    kc = Counter((tuple(rk_names(a)), tuple(rk_names(b))) for _, a, b in k_rows if a or b)
    for k, n in kc.most_common(30):
        print("  slot0=", list(k[0]), " slot1=", list(k[1]), ":", n)
    print("\n[菜单层 ReadJoystick 输出 N 探针]:")
    for k, n in n_menu.most_common(20):
        print("  菜单收到位:", list(k), ":", n)
    print("\n[ReadUSBJoy 返回值 J 探针]:")
    for a, c in sorted(jret.items()):
        print(f"  a=0x{a:x}:", [(list(k), n) for k, n in c.most_common(8)])
    print("\n[hat EVIOCGABS 低频快照 (slot,code,value)]:", dict(hat_snap))

if __name__ == '__main__':
    main(sys.argv[1])
