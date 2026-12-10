#!/bin/bash
# R508: 决定性 A/B —— c8631fcd(sram) vs efc30ea5(both) 同一 1941.zip 街机路径
# 判据: 游戏期 core 是否读 000.dat 游戏分片(ZIPNAME caller=core) + dispFlip D 打点次数
set -u
cd /sdcard/rk
echo "==== R508 start $(date -u +%FT%TZ) ===="
RD=/tmp/arm-root-device
[ -d "$RD/usr" ] || { rm -rf "$RD"; mkdir -p "$RD"; cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"
[ -f /tmp/r460_shim.so ] || CC="zig cc" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r460_shim.so >/dev/null 2>&1

run_side() {
  local side="$1" src="$2"
  echo "==== [$side] src=$src ===="
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/000 /sdcard/002 /sdcard/cubegm/saves/ARCADE
  cp -f /sdcard/factory_dat/1941.zip /sdcard/000/1941.zip
  [ -f /sdcard/factory_dat/000.dat ] && cp -f /sdcard/factory_dat/000.dat /sdcard/000/000.dat
  python3 - << 'PYEOF'
import re
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file="/sdcard/000/1941.zip" driver="" />',d,count=1)
if '<logfile>' in d2:
    d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else:
    d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode())
PYEOF
  cp -f "$src" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r460_shim.so /sdcard/cubegm/guest_shim.so
  rm -rf /sdcard/cubegm/_diag; rm -f /sdcard/cubegm/debug.log
  ( cd /sdcard/cubegm && timeout 75 qemu-arm-static -L "$RD" -cpu cortex-a7 \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
      -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r508_so_${side}.txt 2> /tmp/r508_se_${side}.txt )
  local ex=$?
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log /tmp/r508_dbg_${side}.log
  [ -f /sdcard/cubegm/_diag/trace.log ] && cp -f /sdcard/cubegm/_diag/trace.log /tmp/r508_trace_${side}.log
  local d=$(grep -ac "IOEV tag=D" /tmp/r508_trace_${side}.log 2>/dev/null)
  local mui=$(grep -ac "mui_run_game" /tmp/r508_dbg_${side}.log 2>/dev/null)
  local use=$(grep -ac "use .*to run" /tmp/r508_dbg_${side}.log 2>/dev/null)
  local fba=$(grep -ac "Exit fba here\|unsupport" /tmp/r508_dbg_${side}.log 2>/dev/null)
  echo "RESULT|$side|exit=$ex|dispFlip_D=$d|mui_run_game=$mui|useToRun=$use|fbaExit=$fba"
}

run_side sram  build/rkgame.rebuilt.elf
run_side both  build/rkgame.diag.efc30ea5
echo "==== R508 end $(date -u +%FT%TZ) ===="