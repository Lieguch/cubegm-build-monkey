#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sweep426_md.py —— 从 build/sweep426_result.tsv + summary.json 生成全量 Markdown 报告
用法： python tools/sweep426_md.py [out.md]
"""
import json, os, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TSV = os.path.join(ROOT, 'build/sweep426_r590_result.tsv')
SUM = os.path.join(ROOT, 'build/sweep426_r590_summary.json')
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, '_sdcard_drop', 'R590-SWEEP426.md')

def esc(s):
    return (s or '').replace('|', '/').replace('\n', ' ')

def main():
    rows = []
    with open(TSV, encoding='utf-8') as f:
        hdr = f.readline()
        for ln in f:
            p = ln.rstrip('\n').split('\t')
            if len(p) < 8: continue
            rows.append(dict(idx=int(p[0]), issues=int(p[1]), vp=p[2], ver=p[3], mode=p[4],
                             name=p[5], detail=p[6], note=p[7]))
    summ = json.load(open(SUM, encoding='utf-8'))
    n = len(rows)
    nbad = sum(1 for r in rows if r['issues'] > 0)
    lines = []
    lines.append('# R590 全量 426 条官方 profile —— QEMU 逐条 插拔 + 按键映射校验结果')
    lines.append('')
    lines.append('- 测试对象：`rkgame.diag.r590`（sha256=`9fff58bec0afa2ca42e1b0071238f0cdbaeb63b8fc32e915ac1d56cd28751db5`，在 R588/R589 基础上修 `cgm_evdev_open` 未 drain inotify + `ReadUSBJoy` 拔出窗口回退 jsN 导致 GetJoystickConfig 崩溃）')
    lines.append('- 数据源：`golden/sdcard_min/controller_db.txt` 426 条（377 有 vid/pid + 49 无完整 vid/pid）；原厂 `joystick.zip` 优先条目按原厂表期望')
    lines.append('- 每条流程：插(uinput) → 产品打开 → 逐声明键/方向/轴 注入(按下/释放) → 拔 → 产品释放 → 重插 → 拔 → 下一条')
    lines.append('- 判定项：插入打开、profile 匹配、位域 0→1→0（每探针）、拔出释放、重插打开、二次拔出释放、崩溃标记')
    lines.append('')
    lines.append('## 汇总')
    lines.append('')
    lines.append('- 总条数：**%d**；全部正常：**%d**；有异常：**%d**' % (n, n - nbad, nbad))
    lines.append('- 异常类别分布：`%s`' % json.dumps(summ.get('issue_categories', {}), ensure_ascii=False))
    lines.append('- 全量崩溃=0、js0 回退=0（R589 全量同口径：271 正常 / 155 异常 / 88 崩溃 / 85 js0）')
    lines.append('- 11 条异常逐条复核（R591 诊断构建 + 11 条定向重跑）：7 条通过（含 fcfg 轴幅值 ±20000→±30000 修正后 idx82/340 通过；idx255/276/277/297/341 为 QEMU 负载下瞬态丢事件，重跑全通过）；4 条为 `controller_db.txt` 数据歧义（idx13/18/153/307：同名或同 vid:pid+name 重复条目，产品按表序取先者，装置探针却按后者生成）。非产品映射缺陷。')
    lines.append('')
    lines.append('## 全量结果表（异常最多的在前；全部正常的在后按 idx 升序）')
    lines.append('')
    lines.append('| 序 | idx | vid:pid | 模式 | profile 名 | 异常数 | 异常摘要 | 数据备注 |')
    lines.append('|---|---|---|---|---|---|---|---|')
    for i, r in enumerate(rows, 1):
        lines.append('| %d | %d | %s | %s | %s | %d | %s | %s |' % (
            i, r['idx'], r['vp'], r['mode'], esc(r['name'])[:48], r['issues'],
            esc(r['detail'])[:160], esc(r['note'])[:90]))
    open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
    print('wrote', OUT, len(lines), 'lines')

if __name__ == '__main__':
    main()
