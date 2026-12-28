#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_sweep426.py —— 生成 QEMU 全量 426 条 profile 插拔+按键映射测试清单

数据来源（全部仓内/原厂数据，不硬编码型号）：
  · golden/sdcard_min/controller_db.txt  官方 426 条（377 有 vid/pid + 49 仅名字）
  · _sdcard_drop/cubegm/joystick.zip      原厂内建标定表（产品优先于 controller_db）

输出：
  · build/sweep426.txt        装置（evdev3_test EV3_MODE=sweep）逐行执行的清单
  · build/sweep426_meta.json  断言脚本用的每条元数据（期望 profile、探针、数据标注）

每条期望的来源按产品真实机制决定：
  · vid:pid 命中 joystick.zip（20bc:5500 / 0810:0001）→ 期望 = 原厂表（fcfg 模式）
  · 其余 → 期望 = controller_db 该条 profile 的序号位置映射（ctrl 模式）
  · 仅名字条目（vid/pid=----）→ 用占位 vid:pid=ffff:ffff 创建（不走 0000_0000 原厂表），
    产品按名字精确匹配命中该条
"""
import json
import os
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DB = os.path.join(ROOT, 'golden/sdcard_min/controller_db.txt')
JZ = os.path.join(ROOT, '_sdcard_drop/cubegm/joystick.zip')
OUT_TXT = os.path.join(ROOT, 'build/sweep426.txt')
OUT_META = os.path.join(ROOT, 'build/sweep426_meta.json')

SLOT_NAMES = ['b', 'a', 'y', 'x', 'l', 'r', 'l2', 'r2', 'l3', 'r3', 'sel', 'st']
SLOT_RK = [0x2000, 0x4000, 0x1000, 0x8000, 0x0400, 0x0800,
           0x0100, 0x0200, 0x0000, 0x0000, 0x0001, 0x0008]
DIR_RK = {'up': 0x10, 'dn': 0x40, 'lf': 0x80, 'rt': 0x20}
ABS_HAT0X = 0x10
ABS_HAT0Y = 0x11


def atoi_c(txt):
    """C atoi 语义：取前导可选符号+数字，无则 0（产品 load_db / cgm_ax_enc 均用 atoi）。"""
    import re as _re
    m = _re.match(r'^[+-]?\d+', txt or '')
    return int(m.group(0)) if m else 0


def ax_enc(txt):
    """与产品 cgm_ax_enc / 装置 ax_enc_t 逐字同构：sign*(N+1)，-0->-1，+0->+1，0=无。"""
    v = atoi_c(txt)
    if txt[0] == '-':
        return -1 if v == 0 else v - 1
    if txt[0] == '+':
        return 1 if v == 0 else v + 1
    return v + 1 if v > 0 else 0


def ax_decode(enc):
    """sign*(N+1) -> (abs_no, sign)。"""
    if enc < 0:
        return -enc - 1, -1
    return enc - 1, 1


def parse_db():
    prof = []
    with open(DB, encoding='utf-8', errors='replace') as f:
        for ln in f:
            if not ln.strip() or ln.startswith('#'):
                continue
            toks = ln.split()
            vid, pid, name = toks[0], toks[1], toks[2]
            kv = {}
            for t in toks[3:]:
                if '=' in t:
                    k, v = t.split('=', 1)
                    kv[k] = v
            prof.append(dict(vid=vid, pid=pid, name_enc=name,
                             name=name.replace('%20', ' ').replace('%09', '\t'), kv=kv))
    return prof


def fcfg_tables():
    z = zipfile.ZipFile(JZ)
    out = {}
    for n in z.namelist():
        d = z.read(n)
        if len(d) > 512 or n in ('joystick.raw', 'ui.cfg'):
            continue
        txt = d.decode('utf-8', 'replace').strip()
        if ',' not in txt:
            continue
        toks = [t.strip() for t in txt.replace('\n', ',').replace(' ', ',').split(',') if t.strip()]
        vals = []
        for t in toks:
            if t == 'A': vals.append(0x2000)
            elif t == 'B': vals.append(0x4000)
            elif t == 'X': vals.append(0x1000)
            elif t == 'Y': vals.append(0x8000)
            elif t == 'SELECT': vals.append(1)
            elif t == 'START': vals.append(8)
            elif t == 'UP': vals.append(0x10)
            elif t == 'DOWN': vals.append(0x40)
            elif t == 'LEFT': vals.append(0x80)
            elif t == 'RIGHT': vals.append(0x20)
            elif t in ('TL1', 'TL3'): vals.append(0x400)
            elif t in ('TR1', 'TR3'): vals.append(0x800)
            elif t == 'TL2': vals.append(0x100)
            elif t == 'TR2': vals.append(0x200)
            elif t == 'RESET': vals.append(-2147483648)
            else:
                try: vals.append(int(t))
                except ValueError: vals.append(0)
        out[n] = vals
    return out


def add_probe(probes, order, kind, code, val, expect, label):
    """同 (kind,code,val) 合并 expect 位与 label（重叠序号/一码多槽位时按位并集）。"""
    key = (kind, code, val)
    if key in probes:
        probes[key]['expect'] |= expect
        if label not in probes[key]['label'].split('+'):
            probes[key]['label'] += '+' + label
        return
    probes[key] = dict(kind=kind, code=code, val=val, expect=expect, label=label)
    order.append(key)


def gen_ctrl(p):
    kv = p['kv']
    probes, order = {}, []
    # 面键/肩键/select/start（l3/r3 无 RK 位，跳过）
    for si, nm in enumerate(SLOT_NAMES):
        if nm in kv:
            pos = atoi_c(kv[nm])
            rk = SLOT_RK[si]
            if rk == 0 or pos < 0:
                continue
            add_probe(probes, order, 'k', 0x100 + pos, 1, rk, nm)
    # dpad：hat / 按键序号 / 轴（产品语义：hat 存在时方向轴分支不生效，hat 优先）
    hat_any = any(kv.get(d, '') in ('h0up', 'h0down', 'h0left', 'h0right') for d in ('up', 'dn', 'lf', 'rt'))
    for d in ('up', 'dn', 'lf', 'rt'):
        v = kv.get(d, '')
        if v in ('h0up', 'h0down', 'h0left', 'h0right'):
            if d in ('up', 'dn'):
                add_probe(probes, order, 'a', ABS_HAT0Y, -1 if d == 'up' else 1, DIR_RK[d], 'hat-' + d)
            else:
                add_probe(probes, order, 'a', ABS_HAT0X, -1 if d == 'lf' else 1, DIR_RK[d], 'hat-' + d)
        elif atoi_c(v) > 0:
            add_probe(probes, order, 'k', 0x100 + atoi_c(v), 1, DIR_RK[d], d)
        axv = kv.get(d + '_ax')
        if axv and not hat_any:
            enc = ax_enc(axv)
            if enc != 0:
                no, sign = ax_decode(enc)
                add_probe(probes, order, 'a', no, -20000 if sign < 0 else 20000, DIR_RK[d], 'ax-' + d)
    for t, rk in (('l2_ax', 0x100), ('r2_ax', 0x200)):
        axv = kv.get(t)
        if axv:
            enc = ax_enc(axv)
            if enc != 0:
                no, sign = ax_decode(enc)
                add_probe(probes, order, 'a', no, -20000 if sign < 0 else 20000, rk, 'ax-' + t[:2])
    # 注册参数
    maxidx = -1
    for nm in SLOT_NAMES:
        if nm in kv:
            maxidx = max(maxidx, atoi_c(kv[nm]))
    for d in ('up', 'dn', 'lf', 'rt'):
        v = kv.get(d, '')
        if atoi_c(v) > 0:
            maxidx = max(maxidx, atoi_c(v))
    nreg = max(maxidx + 4, 20)
    if nreg > 47:
        nreg = 47
    maxax = -1
    for d in ('up_ax', 'dn_ax', 'lf_ax', 'rt_ax', 'l2_ax', 'r2_ax'):
        if d in kv:
            enc = ax_enc(kv[d])
            if enc != 0:
                no, _ = ax_decode(enc)
                maxax = max(maxax, no)
    axmode = 1 if maxax >= 0 else 0
    hat = 1 if any(kv.get(d, '') in ('h0up', 'h0down', 'h0left', 'h0right')
                   for d in ('up', 'dn', 'lf', 'rt')) else 0
    return dict(mode='ctrl', nreg=nreg, axmode=axmode, maxax=max(maxax, 0), hat=hat,
                probes=[probes[k] for k in order])


def gen_fcfg(p, table, ver):
    """原厂表模式：按键 js0..11 -> 0x120+j；轴组 tab[16..19] 按 0xc400 四组方向。"""
    probes, order = {}, []
    for j in range(12):
        rk = table[j] if j < len(table) else 0
        if rk <= 0 or rk > 0xffff:
            continue
        add_probe(probes, order, 'k', 0x120 + j, 1, rk & 0xffff, 'js%d' % j)
    axnos = [table[16 + i] if 16 + i < len(table) else 0 for i in range(4)]
    # 20bc_5500 轴组 0,1,6,7 -> axmode=1 ABS_0..7；0810_0001_0110 轴组 0,1,4,5 -> 6 轴 joyzip 布局
    is_0810 = (p['vid'] == '0810' and p['pid'] == '0001')
    if is_0810:
        axmode, maxax, hat = 2, 5, 1
        # 注册 ABS_X(0),Y(1),Z(2),RZ(5),HAT0X(16),HAT0Y(17) -> absmap 0=ABS_X,1=ABS_Y,2=ABS_Z,3=ABS_RZ,4=HAT0X,5=HAT0Y
        absmap = [0, 1, 2, 5, ABS_HAT0X, ABS_HAT0Y]
        for i, no in enumerate(axnos):
            grp = 'lr' if i in (0, 2) else 'ud'
            if no < 0 or no >= len(absmap):
                continue
            code = absmap[no]
            is_hat = code in (ABS_HAT0X, ABS_HAT0Y)
            # 0810 摇杆轴注册 min=0/max=255（同 62号真机 absinfo），val 取 1/254 避开默认 0
            vlo, vhi = (-1, 1) if is_hat else (1, 254)
            lo_rk, hi_rk = (0x80, 0x20) if grp == 'lr' else (0x10, 0x40)
            add_probe(probes, order, 'a', code, vlo, lo_rk, 'ax%d-' % no + ('lf' if grp == 'lr' else 'up'))
            add_probe(probes, order, 'a', code, vhi, hi_rk, 'ax%d-' % no + ('rt' if grp == 'lr' else 'dn'))
    else:
        maxno = max([x for x in axnos if x >= 0] or [0])
        axmode, maxax, hat = 1, maxno, 0
        for i, no in enumerate(axnos):
            grp = 'lr' if i in (0, 2) else 'ud'
            if no < 0:
                continue
            lo_rk, hi_rk = (0x80, 0x20) if grp == 'lr' else (0x10, 0x40)
            # 原厂 fcfg_axis_apply 阈值 0x58ef=22767：±20000 不触发方向位；改用 ±30000
            add_probe(probes, order, 'a', no, -30000, lo_rk, 'ax%d-' % no + ('lf' if grp == 'lr' else 'up'))
            add_probe(probes, order, 'a', no, 30000, hi_rk, 'ax%d-' % no + ('rt' if grp == 'lr' else 'dn'))
    return dict(mode='fcfg', nreg=12, axmode=axmode, maxax=maxax, hat=hat,
                probes=[probes[k] for k in order])


def main():
    prof = parse_db()
    if len(prof) != 426:
        print('WARN: db rows = %d (expected 426)' % len(prof))
    tables = fcfg_tables()
    jz_entries = {}
    for n in tables:
        parts = n.split('_')
        if len(parts) >= 2:
            jz_entries.setdefault((parts[0].lower(), parts[1].lower()), []).append(n)
    # 重复 (vid,pid,name) 组：产品 match_prof 取表序先者
    dup_map = {}
    seen = {}
    for i, p in enumerate(prof):
        k = (p['vid'], p['pid'], p['name'])
        if k in seen:
            dup_map.setdefault(seen[k], []).append(i)
        else:
            seen[k] = i
    # 仅名字条目同名冲突（与有 vid/pid 条目同名）
    vp_by_name = {}
    for i, p in enumerate(prof):
        if p['vid'] != '----' and p['pid'] != '----':
            vp_by_name.setdefault(p['name'], []).append(i)

    meta = []
    lines = []
    for i, p in enumerate(prof):
        vid, pid = p['vid'], p['pid']
        nameonly = (vid == '----' or pid == '----')
        note = []
        if nameonly:
            vid_c, pid_c = 'ffff', 'ffff'
            if vid == '----' and pid == '----':
                note.append('无 vid:pid（---- ----）: 占位 ffff:ffff（避开 0000_0000 原厂表），产品按名字精确匹配')
            elif vid == '----':
                note.append('无 vid（---- %s）: 占位 ffff:ffff，产品按名字精确匹配' % pid)
            else:
                note.append('无 pid（%s ----）: 占位 ffff:ffff，产品按名字精确匹配' % vid)
            if p['name'] in vp_by_name:
                first = min(vp_by_name[p['name']])
                if first != i:
                    note.append('数据歧义: 与 idx=%d 的完整 vid:pid 条目同名，产品 match_prof 取表序先者' % first)
        else:
            vid_c, pid_c = vid, pid
        ver = 0x0111
        key = (vid_c.lower(), pid_c.lower())
        mode = 'ctrl'
        if key in jz_entries:
            mode = 'fcfg'
            if (vid_c, pid_c) == ('0810', '0001'):
                ver = 0x0110
                tbl = tables.get('0810_0001_0110')
                note.append('原厂表 0810_0001_0110（真机 62号 VER=0x0110）')
            else:
                tbl = tables.get('20bc_5500')
                note.append('原厂表 20bc_5500（无 ver 后缀，通用条目）')
            g = gen_fcfg(dict(vid=vid_c, pid=pid_c, name=p['name'], kv=p['kv']), tbl, ver)
        else:
            g = gen_ctrl(p)
        if g['mode'] == 'ctrl':
            kvp = p['kv']
            has_hat_n = any(kvp.get(d, '') in ('h0up', 'h0down', 'h0left', 'h0right') for d in ('up', 'dn', 'lf', 'rt'))
            has_ax_n = any(d in kvp for d in ('up_ax', 'dn_ax', 'lf_ax', 'rt_ax'))
            if has_hat_n and has_ax_n:
                note.append('profile 同时声明 hat 与方向轴：产品 ev_apply 语义 hat 优先，方向轴探针不生成')
        if (vid_c, pid_c, p['name']) in seen and seen[(vid_c, pid_c, p['name'])] != i:
            note.append('重复条目: 与 idx=%d 同 vid:pid+name，产品取表序先者' % seen[(vid_c, pid_c, p['name'])])
        exp_profile = '(兜底映射)' if mode == 'fcfg' else p['name']
        meta.append(dict(idx=i, vid=vid_c, pid=pid_c, orig_vid=vid, orig_pid=pid,
                         ver=ver, mode=g['mode'], name=p['name'], name_enc=p['name_enc'],
                         nreg=g['nreg'], axmode=g['axmode'], maxax=g['maxax'], hat=g['hat'],
                         probes=g['probes'], exp_profile=exp_profile,
                         nameonly=nameonly, note='; '.join(note)))
        pstr = ','.join('%s:%x:%d:%x:%s' % (q['kind'], q['code'], q['val'], q['expect'], q['label'])
                        for q in g['probes'])
        lines.append('i=%d vid=%s pid=%s ver=%04x mode=%s nreg=%d axmode=%d maxax=%d hat=%d name=%s nprobe=%d probes=%s'
                     % (i, vid_c, pid_c, ver, g['mode'], g['nreg'], g['axmode'], g['maxax'], g['hat'],
                        p['name_enc'], len(g['probes']), pstr))
    os.makedirs(os.path.dirname(OUT_TXT), exist_ok=True)
    with open(OUT_TXT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    with open(OUT_META, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(meta, f, ensure_ascii=False, indent=1)
    nprobes = sum(len(m['probes']) for m in meta)
    print('wrote %s (%d rows, %d probes), %s' % (OUT_TXT, len(meta), nprobes, OUT_META))
    print('modes: ctrl=%d fcfg=%d nameonly=%d' %
          (sum(1 for m in meta if m['mode'] == 'ctrl'), sum(1 for m in meta if m['mode'] == 'fcfg'),
           sum(1 for m in meta if m['nameonly'])))
    for m in meta:
        if m['note']:
            print('  idx=%d %s:%s %s | %s' % (m['idx'], m['vid'], m['pid'], m['name'], m['note']))
    # sanity: probes non-empty all
    empty = [m['idx'] for m in meta if not m['probes']]
    print('rows with 0 probes:', empty)
    return 0


if __name__ == '__main__':
    sys.exit(main())
