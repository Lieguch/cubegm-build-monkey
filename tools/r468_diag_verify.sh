#!/bin/bash
# R468: 诊断版(efc30ea5 = SRAM+diag+evdev) 三链验证 —— 用带日志的版本补做验收验证
# 目标：诊断版也必须过三链（启动链 + 9模拟器ROM加载链 + SRAM成功链），并确认 diag 日志产出
# 产物 = build/rkgame.diag（含 cgm_diag/cgm_sram/__wrap__），真机异常可回 InstaBox 分析
set -u
cd /sdcard/rk
echo "==== R468 诊断版三链验证 start $(date -u +%FT%TZ) ===="
[ -f build/rkgame.diag ] || { echo "FATAL 缺诊断版"; exit 1; }
echo "诊断版 sha=$(sha256sum build/rkgame.diag | cut -c1-16) build=$(strings build/rkgame.diag | grep -oE 'Dec +[0-9]+ +2026' | head -1)"

# 环境
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"
mkdir -p report/stublib report/drmstublib report/alsastublib
ZIG="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null)"
[ -n "$(command -v zig 2>/dev/null)" ] && ZIG="zig"
CC_ARM="$ZIG cc"; [ "$ZIG" = "zig" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || true
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r468_shim.so >/dev/null 2>&1 || { echo "FATAL shim"; exit 1; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"

SAMPLES="
000|000_1941.zip|000|neogeo/fba
001|001_10yard.zip|001|nes/fc
002|002_2020baseball.zip|002|snes9x/sfc
003|003_92barca.zip|003|md
004|004_rockman.zip|004|mgba/gba
005|005_ada.zip|005|gb/vbam
006|006_bowling.zip|006|gb/vbam
008|008_pac.man.A26|008|atari2600/stella
"

run_one() {
  TAG=$1; ROMF=$2; DIR=$3
  local src=build/rkgame.diag
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/"$DIR" /sdcard/cubegm/states/"$DIR" /sdcard/cubegm/_diag
  printf 'level = 3\n' > /sdcard/cubegm/_diag/cfg.ini
  local romname; romname=$(basename "$ROMF" | sed "s/^00[0-9]_//")
  mkdir -p "/sdcard/$DIR"
  cp -f "build/_exp/r460/$ROMF" "/sdcard/$DIR/$romname"
  [ -f "golden/sdcard_min/$DIR.dat" ] && cp -f "golden/sdcard_min/$DIR.dat" "/sdcard/$DIR/$DIR.dat"
  python3 - << 'PYEOF'
import re
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file="" driver="" />',d,count=1)
if '<logfile>' in d2:
    d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else:
    d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode('utf-8'))
PYEOF
  python3 - "$DIR/$romname" << 'PYEOF'
import zipfile, struct, sys
entry=sys.argv[1]
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', entry.encode())
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
  cp -f "$src" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r468_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log /sdcard/cubegm/_diag/trace.log
  ( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r468_so_${TAG}.txt 2> /tmp/r468_se_${TAG}.txt )
  local ex=$?
  local key; key=$(grep -aE "mui_run_game|with cores|RomName" /sdcard/cubegm/debug.log 2>/dev/null | head -3 | tr '\n' ';')
  local dhash; dhash=$(grep -aoE "hash=[0-9a-f]{8}" /tmp/r468_se_${TAG}.txt 2>/dev/null | head -1)
  local diag_logs; diag_logs=$(ls /sdcard/cubegm/_diag/trace.log 2>/dev/null | wc -l)
  echo "RESULT|$TAG|diag|exit=$ex|hash=$dhash|diag_log=$diag_logs|$key"
}

echo "$SAMPLES" | while IFS='|' read -r TAG ROMF DIR CLUE; do
  [ -z "$TAG" ] && continue
  run_one "$TAG" "$ROMF" "$DIR"
done

echo "=== SRAM 链（诊断版 langrisser2 TWOPASS）==="
ROM_DIR=003; ROM_FILE=langrisser2.bin
cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
mkdir -p /sdcard/cubegm/saves/$ROM_DIR /sdcard/cubegm/_diag
printf 'level = 3\n' > /sdcard/cubegm/_diag/cfg.ini
cp -f build/_exp/langrisser2.bin "/sdcard/$ROM_DIR/$ROM_FILE"
python3 - << 'PYEOF'
import re,zipfile,struct
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file="" driver="" />',d,count=1)
d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1) if '<logfile>' in d2 else d2.replace('<config>','<logfile>/sdcard/cubegm/debug.log</logfile><config>',1)
open(p,'wb').write(d2.encode())
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z: z.writestr('fileinfo.txt','003/langrisser2.bin'.encode())
m=bytearray(open('/sdcard/cubegm/menu.log','rb').read())
struct.pack_into('<I',m,0,0);struct.pack_into('<I',m,284,0);struct.pack_into('<I',m,288,0)
open('/sdcard/cubegm/menu.log','wb').write(bytes(m))
PYEOF
cp -f build/rkgame.diag /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
cp -f /tmp/r468_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
# 第一遍
rm -f /sdcard/cubegm/_diag/trace.log /sdcard/cubegm/saves/$ROM_DIR/*.srm
( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
   -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so -E LD_LIBRARY_PATH="$LIBP" \
   -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
   -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
   -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
   -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 -E CGM_ABI_PROBE=1 \
   -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
   /sdcard/cubegm/rkgame > /tmp/r468_sram1_so.txt 2> /tmp/r468_sram1_se.txt )
echo "SRAM pass1 exit=$? .srm=$(ls -la /sdcard/cubegm/saves/$ROM_DIR/*.srm 2>/dev/null | awk '{print $5}')B sha=$(sha256sum /sdcard/cubegm/saves/$ROM_DIR/langrisser2.srm 2>/dev/null | cut -c1-16)"
# 第二遍（删 .sav 留 .srm）
rm -f /sdcard/cubegm/saves/$ROM_DIR/*.sav /sdcard/cubegm/_diag/trace.log
( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
   -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so -E LD_LIBRARY_PATH="$LIBP" \
   -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
   -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
   -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
   -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 -E CGM_ABI_PROBE=1 \
   -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
   /sdcard/cubegm/rkgame > /tmp/r468_sram2_so.txt 2> /tmp/r468_sram2_se.txt )
echo "SRAM pass2 exit=$? 读回(O_RDONLY): $(grep -ac 'langrisser2.srm.*O_RDONLY' /tmp/r468_sram2_se.txt 2>/dev/null)"

echo "==== R468 end $(date -u +%FT%TZ) ===="