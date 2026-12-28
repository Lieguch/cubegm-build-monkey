#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sweep426_report.py —— 全量 426 条 profile 插拔+按键映射测试结果对账

R589 修正：IOEV 探针行经 trace.log tail|grep 转发到串口有严重滞后（跨设备段），
不能用串口行顺序分段。改为双源 + 单调毫秒对齐：
  · console 日志：EV3 边界行（带 t=<ms>，CLOCK_MONOTONIC）+ [evdev] 打开行 + 崩溃标记
  · trace.log  ：IOEV tag=K/k（joy_key 位域，带同源毫秒时间戳）+ tag=E（REMOVED）
  · 每条按 [SWEEP t, UNPLUG t) 取首次位域序列；[UNPLUG t, REINSERT t) 查拔出释放；
    [UNPLUG2 t, 下一 SWEEP t) 查二次拔出释放；打开行按 console 顺序段内计数。

用法：
  python tools/sweep426_report.py <console_log> [...] --trace <trace_log> [...]
输出：
  build/sweep426_result.tsv（异常最多在前，正常在后按 idx）
  build/sweep426_summary.json
"""
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
META = os.path.join(ROOT, 'build/sweep426_meta.json')
OUT_TSV = os.path.join(ROOT, 'build/sweep426_result.tsv')
OUT_SUM = os.path.join(ROOT, 'build/sweep426_summary.json')

RE_SWEEP = re.compile(r'EV3 SWEEP i=(\d+) .*t=(\d+)')
RE_UNPLUG = re.compile(r'EV3 UNPLUG i=(\d+)\s+t=(\d+)')
RE_REINSERT = re.compile(r'EV3 REINSERT i=(\d+)\s+t=(\d+)')
RE_UNPLUG2 = re.compile(r'EV3 UNPLUG2 i=(\d+)\s+t=(\d+)')
RE_DONE = re.compile(r'EV3 SWEEP_DONE i=(\d+)\s+t=(\d+)')
RE_OPEN = re.compile(
    r"\[evdev\] slot(\d) 打开 (\S+)\s+name='([^']*)' vid:pid=([0-9a-fA-F]{4}):([0-9a-fA-F]{4}) "
    r"ver=([0-9a-fA-F]+) btn_n=(\d+) ax_n=(\d+) members=(\d+) aligned=(\d+) profile=(.*)$")
RE_TR = re.compile(r'^\s*(\d+)\s+IOEV\s+tag=([A-Za-z])\s+a=0x([0-9a-fA-F]+)\s+b=0x([0-9a-fA-F]+)')
CRASH_RE = re.compile(r'double free|corruption|真崩溃|Segmentation fault|Assertion|\babort\b')


def bit_rise_fall(seq, e):
    risen = any((seq[i] & e) == 0 and (seq[i + 1] & e) == e for i in range(len(seq) - 1))
    fallen = any((seq[i] & e) == e and (seq[i + 1] & e) == 0 for i in range(len(seq) - 1))
    return risen, fallen


def parse_console(path):
    segs = {}
    cur = None
    order = []
    with open(path, encoding='utf-8', errors='replace') as f:
        for ln in f:
            m = RE_SWEEP.search(ln)
            if m:
                idx, t = int(m.group(1)), int(m.group(2))
                cur = dict(idx=idx, t_s=t, t_u=None, t_r=None, t_u2=None, t_d=None,
                           opens=[], crash=0, swfail=0, reinsertfail=0)
                segs[idx] = cur
                order.append(idx)
                continue
            m = RE_OPEN.search(ln)
            if m and cur is not None:
                cur['opens'].append(dict(slot=int(m.group(1)), dev=m.group(2), name=m.group(3),
                                         vid=m.group(4).lower(), pid=m.group(5).lower(),
                                         ver=int(m.group(6), 16), btn_n=int(m.group(7)),
                                         ax_n=int(m.group(8)), members=int(m.group(9)),
                                         aligned=int(m.group(10)), profile=m.group(11).strip()))
                continue
            if cur is not None:
                if CRASH_RE.search(ln):
                    cur['crash'] += 1
                m = RE_UNPLUG.search(ln)
                if m: cur['t_u'] = int(m.group(2)); continue
                m = RE_REINSERT.search(ln)
                if m: cur['t_r'] = int(m.group(2)); continue
                m = RE_UNPLUG2.search(ln)
                if m: cur['t_u2'] = int(m.group(2)); continue
                m = RE_DONE.search(ln)
                if m: cur['t_d'] = int(m.group(2)); continue
                if 'EV3 SWEEPFAIL' in ln: cur['swfail'] += 1
                if 'EV3 REINSERTFAIL' in ln: cur['reinsertfail'] += 1
    return segs, order


def parse_trace(paths):
    ev = []
    for p in paths:
        with open(p, encoding='utf-8', errors='replace') as f:
            for ln in f:
                m = RE_TR.match(ln)
                if m:
                    ev.append((int(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)))
    ev.sort(key=lambda x: x[0])
    return ev


def kseq_slot(ev, t0, t1, slot, base):
    seq = [base]
    for t, tag, a, b in ev:
        if t < t0 or t >= t1:
            continue
        if slot == 0 and tag == 'K': seq.append(a)
        elif slot == 1 and tag == 'K': seq.append(b)
        elif slot == 2 and tag == 'k': seq.append(a)
        elif slot == 3 and tag == 'k': seq.append(b)
    return seq


def base_at(ev, t, slot):
    v = 0
    for et, tag, a, b in ev:
        if et >= t:
            break
        if slot == 0 and tag == 'K': v = a
        elif slot == 1 and tag == 'K': v = b
        elif slot == 2 and tag == 'k': v = a
        elif slot == 3 and tag == 'k': v = b
    return v


def removed_count(ev, t0, t1):
    n = 0
    for t, tag, a, b in ev:
        if t < t0 or t >= t1:
            continue
        if tag == 'E' and a == 0x08:
            n += 1
    return n


def match_opens(opens, meta):
    return [o for o in opens if o['name'] == meta['name']
            and o['vid'] == meta['vid'] and o['pid'] == meta['pid']]


def eval_idx(meta, seg, next_t_s, ev):
    issues, detail = [], []
    if seg is None:
        return ['未测（日志无此条）'], detail
    if seg['swfail']:
        issues.append('装置创建失败(SWEEPFAIL)')
    opens = match_opens(seg['opens'], meta)
    o = opens[0] if opens else None
    if o is None:
        issues.append('插入未打开')
        if seg['opens']:
            oo = seg['opens'][0]
            detail.append('打开行 name=%r vid:pid=%s:%s profile=%r' % (oo['name'], oo['vid'], oo['pid'], oo['profile']))
    else:
        exp_prof = meta['exp_profile']
        if o['profile'] != exp_prof:
            issues.append('profile不匹配(实际=%s)' % o['profile'])
            detail.append('exp=%r got=%r aligned=%d' % (exp_prof, o['profile'], o['aligned']))
        t_s, t_u = seg['t_s'], seg['t_u']
        if t_u is None:
            issues.append('无UNPLUG标记')
        else:
            slot = o['slot']
            seq = kseq_slot(ev, t_s, t_u, slot, base_at(ev, t_s, slot))
            bad = []
            for p in meta['probes']:
                e = p['expect'] & 0xffff
                if not e:
                    continue
                risen, fallen = bit_rise_fall(seq, e)
                if not (risen and fallen):
                    bad.append('%s:0x%04x(r=%d f=%d)' % (p['label'], e, risen, fallen))
            if bad:
                issues.append('位域缺失%d/%d' % (len(bad), len([p for p in meta['probes'] if p['expect'] & 0xffff])))
                detail.append('; '.join(bad[:8]))
            if len(seq) < 3:
                detail.append('K行数=%d' % len(seq))
    if seg['t_u'] is not None:
        t_end = seg['t_r'] if seg['t_r'] is not None else (seg['t_d'] if seg['t_d'] is not None else seg['t_u'] + 2000)
        if removed_count(ev, seg['t_u'] - 250, t_end) < 1:
            issues.append('拔出未释放')
    if seg['t_r'] is not None:
        if seg['reinsertfail']:
            issues.append('重插创建失败')
        if len(opens) < 2:
            issues.append('重插未打开')
    if seg['t_u2'] is not None:
        t_hi = seg['t_d'] + 1500 if seg['t_d'] is not None else seg['t_u2'] + 2000
        if next_t_s is not None and t_hi > next_t_s:
            t_hi = next_t_s
        if removed_count(ev, seg['t_u2'] - 250, t_hi) < 1:
            issues.append('二次拔出未释放')
    if seg['crash']:
        issues.append('崩溃标记x%d' % seg['crash'])
    return issues, detail


def main():
    args = sys.argv[1:]
    pairs = []
    console, traces = [], []
    i = 0
    while i < len(args):
        if args[i] == '--pair':
            pairs.append((args[i + 1], args[i + 2])); i += 3
        elif args[i] == '--trace':
            traces.append(args[i + 1]); i += 2
        else:
            console.append(args[i]); i += 1
    if pairs:
        pass
    elif console:
        pairs.append((console[0], traces[0] if traces else None))
        for c in console[1:]:
            pairs.append((c, traces[0] if traces else None))
    else:
        print('usage: sweep426_report.py --pair <console> <trace> [...]  (or <console> --trace <trace>)')
        return 2
    meta = json.load(open(META, encoding='utf-8'))
    batches = []
    for c, t in pairs:
        segs, order = parse_console(c)
        order = sorted(set(order))
        next_of = {}
        for j, idx in enumerate(order):
            next_of[idx] = order[j + 1] if j + 1 < len(order) else None
        ev = parse_trace([t]) if t else []
        batches.append(dict(segs=segs, next_of=next_of, ev=ev, console=c, trace=t))
    rows = []
    for m in meta:
        issues, detail = ['未测（日志无此条）'], []
        for b in batches:
            if m['idx'] in b['segs']:
                seg = b['segs'][m['idx']]
                nxt = b['next_of'].get(m['idx'])
                nt = b['segs'][nxt]['t_s'] if (nxt is not None and nxt in b['segs']) else None
                issues, detail = eval_idx(m, seg, nt, b['ev'])
                break
        rows.append(dict(idx=m['idx'], vid=m['vid'], pid=m['pid'], ver=m['ver'],
                         mode=m['mode'], name=m['name'], nissues=len(issues),
                         issues='; '.join(issues), detail=' | '.join(detail), note=m['note']))
    rows_sorted = sorted(rows, key=lambda r: (-r['nissues'], r['idx']))
    with open(OUT_TSV, 'w', encoding='utf-8', newline='\n') as f:
        f.write('idx\tissues\tvid:pid\tver\tmode\tname\tissue_detail\tdata_note\n')
        for r in rows_sorted:
            f.write('%d\t%d\t%s:%s\t%04x\t%s\t%s\t%s\t%s\n' % (
                r['idx'], r['nissues'], r['vid'], r['pid'], r['ver'], r['mode'],
                r['name'], (r['issues'] + ' || ' + r['detail']).strip(), r['note']))
    nbad = sum(1 for r in rows if r['nissues'] > 0)
    from collections import Counter
    cats = Counter()
    for r in rows:
        for it in r['issues'].split('; '):
            if not it:
                continue
            k = it.split('(')[0]
            if k.startswith('位域缺失'):
                k = '位域缺失'
            elif k.startswith('崩溃'):
                k = '崩溃标记'
            cats[k] += 1
    summ = dict(total=len(rows), normal=len(rows) - nbad, abnormal=nbad,
                issue_categories=dict(cats.most_common()), pairs=[(c, t) for c, t in pairs])
    with open(OUT_SUM, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(summ, f, ensure_ascii=False, indent=1)
    print('== sweep426: total=%d normal=%d abnormal=%d ==' % (len(rows), len(rows) - nbad, nbad))
    print('issue categories:', dict(cats.most_common()))
    print('--- abnormal rows (issues desc, idx asc) ---')
    for r in rows_sorted:
        if r['nissues'] == 0:
            continue
        print('  idx=%-3d %-4d %s:%s %-4s %-34s | %s%s' % (
            r['idx'], r['nissues'], r['vid'], r['pid'], r['mode'], r['name'][:34],
            r['issues'], (' | ' + r['detail'][:120]) if r['detail'] else ''))
    print('wrote', OUT_TSV, OUT_SUM)
    return 0


if __name__ == '__main__':
    sys.exit(main())
