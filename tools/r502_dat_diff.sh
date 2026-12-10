#!/bin/bash
# R502: 原厂真实 000.dat(229MB) 上的单变量差分实验
# 背景: 35轮真机街机异常。33轮(交付版dcb905ea)与35轮(诊断版efc30ea5)同dat均陷
#       core的Find循环。本实验把原厂dat拷入QEMU，交付版/原厂binary各跑一次。
set -u
cd /sdcard/rk

RD=/tmp/arm-root-device
[ -d "$RD/usr" ] || { rm -rf "$RD"; mkdir -p "$RD"; cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"
[ -f /tmp/r460_shim.so ] || CC="zig cc" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r460_shim.so >/dev/null 2>&1
ls -la /sdcard/factory_dat/000.dat | awk '{print "dat:",$5,$9}'

run_side() {
  local side="$1" src="$2"
  echo "==== [$side] src=$src ===="
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/ARCADE /sdcard/000
  [ -f /sdcard/factory_dat/000.dat ] && cp -f /sdcard/factory_dat/000.dat /sdcard/000/000.dat
  # setting.xml logfile + autorun 置空
  python3 - << 'PYEOF'
import re
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file="" driver="" />',d,count=1)
if '<logfile>' in d2:
    d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else:
    d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode())
PYEOF
  # root.dat 首项 = 原厂 dat
  python3 - << 'PYEOF'
import zipfile, struct
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', b'000/1941.zip')
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
  cp -f "$src" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r460_shim.so /sdcard/cubegm/guest_shim.so
  rm -f /sdcard/cubegm/debug.log
  cp -f /sdcard/factory_dat/1941.zip /sdcard/000/1941.zip
  local t0=$(date +%s)
  ( cd /sdcard/cubegm && timeout 75 qemu-arm-static -L "$RD" -cpu cortex-a7 \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
      -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r502_so_${side}.txt 2> /tmp/r502_se_${side}.txt )
  local ex=$?; local t1=$(date +%s)
  local sz=0; [ -f /sdcard/cubegm/debug.log ] && sz=$(wc -c < /sdcard/cubegm/debug.log)
  local loading=$(grep -ac "Loading" /tmp/r502_dbg_${side}.log 2>/dev/null)
  local run=$(grep -ac "mui_run_game" /tmp/r502_dbg_${side}.log 2>/dev/null)
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log /tmp/r502_dbg_${side}.log
  local exitfba=$(grep -ac "Exit fba here" /tmp/r502_dbg_${side}.log 2>/dev/null)
  local use=$(grep -ac "use.*to run" /tmp/r502_dbg_${side}.log 2>/dev/null)
  echo "RESULT|$side|exit=$ex|dur=$((t1-t0))s|so=$sz|mui_run_game=$run|Loading=$loading|useToRun=$use|ExitFba=$exitfba"
}

run_side factory golden/factory.rkgame.bin
run_side rebuild build/rkgame.rebuilt.elf
echo "==== R502 end $(date -u +%FT%TZ) ===="