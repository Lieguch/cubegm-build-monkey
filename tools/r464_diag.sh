#!/bin/bash
# R464: 构建「SRAM + 诊断仪」二合一诊断版（实机验收专用，带日志产出）
# 机制 = tools/build_diag.sh（默认 CGM_UPGRADE=both ⇒ SRAM+evdev 观测点 + 诊断仪 trace.log/crash.txt/KS）
# ★ R462 教训：InstaBox 上必须用 zig 编（arm-gcc 会链宿主 GLIBC_2.34 / 栈布局崩）
set -u
cd /sdcard/rk
echo "==== R464 诊断版构建 start $(date -u +%FT%TZ) ===="
ZIG="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null)"
[ -n "$(command -v zig 2>/dev/null)" ] && ZIG="zig"
[ -n "$ZIG" ] || { echo "FATAL 无 zig"; exit 11; }
echo "编译器 = $ZIG cc"

# 清旧诊断对象（确保全新）
rm -rf build/diag_obj build/diag_self build/rkgame.diag

# 构建（CGM_UPGRADE=both 默认 ⇒ SRAM+evdev；zig 编）
CC="$ZIG cc" PY=python3 CGM_UPGRADE=both sh tools/build_diag.sh build/rkgame.diag > /tmp/r464_build.log 2>&1
rc=$?
echo "build_diag rc=$rc"
tail -25 /tmp/r464_build.log

if [ ! -f build/rkgame.diag ]; then echo "FATAL 无产物"; exit 1; fi
echo "=== 产物核验 ==="
echo "sha256 = $(sha256sum build/rkgame.diag | cut -c1-16)  size=$(stat -c%s build/rkgame.diag)"
echo "cgm_sram 符号数 = $(nm build/rkgame.diag 2>/dev/null | grep -cE 'cgm_sram')"
echo "cgm_diag 符号数 = $(nm build/rkgame.diag 2>/dev/null | grep -cE 'cgm_diag|cgm_log|cgm_putline')"
echo "cgm_wrap 符号数 = $(nm build/rkgame.diag 2>/dev/null | grep -cE '__wrap_')"
echo "=== 日志产出路径（诊断仪 CGM_DIAG_ROOT=/sdcard/cubegm/_diag）==="
echo "  trace.log / crash.txt / frames.snap.bin / frames.bin / maps.start.txt / cfg.ini"
echo "==== R464 end $(date -u +%FT%TZ) ===="