#!/bin/bash
# R503: 交付版(c8631fcd/rebuild) vs 原厂(factory) 在真机 dat 直路径的行为差分
# 机理链(本轮闭环): fileinfo=000/000.dat -> filelist_run_game -> run_game(DAT)
#   -> (真机)Filetype>0xffff走FBA_Load / (QEMU)立即失败回菜单
#   -> filelist_run_game 尾部重启 DisplayThumbnailThread(缩略图线程)
#   -> 缩略图对每ROM Find(_001失败+_000成功)=每ROM两次全CD扫
# 对比: ZIPNAME模式/openat计数/是否扫完即停(R365/R366:真机9655ms扫完3906条即停)
set -u
cd /sdcard/rk
RD=/tmp/arm-root-device
[ -d "$RD/usr" ] || { rm -rf "$RD"; mkdir -p "$RD"; cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"
[ -f /tmp/r460_shim.so ] || CC="zig cc" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r460_shim.so >/dev/null 2>&1

run_side() {
  local side="$1" src="$2"
  echo "==== [$side] src=$src ===="
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/ARCADE /sdcard/000 /sdcard/002
  [ -f /sdcard/factory_dat/000.dat ] && cp -f /sdcard/factory_dat/000.dat /sdcard/000/000.dat
  [ -f /sdcard/factory_dat/002.dat ] && cp -f /sdcard/factory_dat/002.dat /sdcard/002/002.dat
  [ -f golden/sdcard_min/003.dat ] && mkdir -p /sdcard/003 && cp -f golden/sdcard_min/003.dat /sdcard/003/003.dat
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
  python3 - << 'PYEOF'
import zipfile, struct
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', b'000/000.dat')
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
  cp -f "$src" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r460_shim.so /sdcard/cubegm/guest_shim.so
  rm -f /sdcard/cubegm/debug.log /tmp/r503_se_${side}.txt
  ( cd /sdcard/cubegm && timeout 90 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
      -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r503_so_${side}.txt 2> /tmp/r503_se_${side}.txt )
  local ex=$?
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log /tmp/r503_dbg_${side}.log
  # 证据
  local se=/tmp/r503_se_${side}.txt
  local n000=$(grep -ac '000/000.dat' $se 2>/dev/null)
  local n001=$(grep -ac 'mode="r+b"' $se 2>/dev/null)
  local zn=$(grep -ac 'ZIPNAME' $se 2>/dev/null)
  local zn0=$(grep -acE 'want=".+" got=".+" cmp=0' $se 2>/dev/null)
  local mui=$(grep -ac mui_run_game /tmp/r503_dbg_${side}.log 2>/dev/null)
  echo "RESULT|$side|exit=$ex|mui_run_game=$mui|open000=$n001|zipname=$zn|zname_match=$zn0"
}

run_side factory golden/factory.rkgame.bin
run_side rebuild build/rkgame.rebuilt.elf
echo "==== R503 end $(date -u +%FT%TZ) ===="