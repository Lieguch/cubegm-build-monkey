#!/bin/bash
# R460: K盘 000-008 各抽 1 ROM，menu 模式全链测试（按键/画面/声音/操作）
# 机制 = r459_menu.sh（menu=filelist 映射路径）；每 ROM 跑 factory+rebuild 两侧对比。
# 样本：000_1941/001_10yard/002_2020baseball/003_92barca/004_rockman/005_ada/006_bowling/008_pac.man
set -u
cd /sdcard/rk
echo "==== R460 sweep start $(date -u +%FT%TZ) ===="

# ---- 环境（r459 同款，只建一次）----
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/
rm -f "$RD/MANIFEST.sha256"
mkdir -p report/stublib report/drmstublib report/alsastublib
CC_ARM="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null) cc"
[ -n "$(command -v zig 2>/dev/null)" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || echo "[warn] kms"
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || echo "[warn] drm"
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || echo "[warn] alsa"
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r460_shim.so >/dev/null 2>&1 \
  && echo "shim OK $(wc -c < /tmp/r460_shim.so) B" || { echo "FATAL shim"; exit 1; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
# t13 实测完整按键序列
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"
echo "按键序列长度: ${#INPUT_HEX} 字符"

# ---- 样本清单：TAG|ROM文件|目录|预期core线索 ----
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
  TAG=$1; ROMF=$2; DIR=$3; SIDE=$4
  local src; [ "$SIDE" = factory ] && src=golden/factory.rkgame.bin || src=build/rkgame.rebuilt.elf
  # 铺环境（每 ROM 重置 /sdcard/cubegm，避免跨 ROM 污染）
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/"$DIR" /sdcard/cubegm/states/"$DIR"
  # ROM 布置
  local romname; romname=$(basename "$ROMF" | sed "s/^00[0-9]_//")
  mkdir -p "/sdcard/$DIR"
  cp -f "build/_exp/r460/$ROMF" "/sdcard/$DIR/$romname"
  [ -f "golden/sdcard_min/$DIR.dat" ] && cp -f "golden/sdcard_min/$DIR.dat" "/sdcard/$DIR/$DIR.dat"
  # setting.xml：autorun 置空 + logfile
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
  # root.dat 首项 = 被测 ROM + menu.log 置 0
  python3 - "$DIR/$romname" << 'PYEOF'
import zipfile, struct, sys, os
entry=sys.argv[1]
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', entry.encode())
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
  # 跑
  cp -f "$src" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r460_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log
  ( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
      -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r460_so_${TAG}_${SIDE}.txt 2> /tmp/r460_se_${TAG}_${SIDE}.txt )
  local ex=$?
  # 证据抽取
  local dsize=0; [ -f /sdcard/cubegm/debug.log ] && dsize=$(wc -c < /sdcard/cubegm/debug.log)
  local key; key=$(grep -aE "mui_run_game|with cores|RomName" /sdcard/cubegm/debug.log 2>/dev/null | head -3 | tr '\n' ';')
  local disp; disp=$(grep -ac "abiprobe.*disp#" /tmp/r460_se_${TAG}_${SIDE}.txt 2>/dev/null)
  local dhash; dhash=$(grep -aoE "disp#[0-9]+ .*hash=[0-9a-f]{8}" /tmp/r460_se_${TAG}_${SIDE}.txt 2>/dev/null | grep -oE "hash=[0-9a-f]{8}" | head -1)
  local srm; srm=$(ls /sdcard/cubegm/saves/"$DIR"/*.sav /sdcard/cubegm/saves/"$DIR"/*.srm 2>/dev/null | wc -l)
  echo "RESULT|$TAG|$SIDE|exit=$ex|debug=${dsize}B|disp=$disp|$dhash|srm=$srm|$key"
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log "/tmp/r460_dbg_${TAG}_${SIDE}.log" 2>/dev/null
}

echo "$SAMPLES" | while IFS='|' read -r TAG ROMF DIR CLUE; do
  [ -z "$TAG" ] && continue
  echo "==== [$TAG] $ROMF (dir=$DIR clue=$CLUE) ===="
  run_one "$TAG" "$ROMF" "$DIR" factory
  run_one "$TAG" "$ROMF" "$DIR" rebuild
done

echo "==== R460 sweep end $(date -u +%FT%TZ) ===="