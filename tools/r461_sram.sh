#!/bin/bash
# R461: SRAM 电池存档功能验证（InstaBox）
# 机制 = t13 TWOPASS（R256 隔离判据）+ sram_persist.c round-trip：
#   ① CGM_UPGRADE=sram 重编产物（-DCGM_ENABLE_SRAM + 编 src/upgrade/*.c 含 sram_persist.c）
#   ② 第一遍跑游戏（menu 模式）⇒ SaveDefaultState 落 .srm（电池存档）
#   ③ 第二遍：删 .sav 留 .srm（隔离 zlib savestate 干扰）⇒ retro_load_game 走干净路径
#      ⇒ cgm_sram_load_base 读回 .srm ⇒ strace 应见 O_RDONLY 访问 .srm
# 判据：.srm 文件产生（第一遍）+ 第二遍 strace 读回 .srm（O_RDONLY）+ 两侧（factory/rebuild）对照
set -u
cd /sdcard/rk
echo "==== R461 SRAM verify start $(date -u +%FT%TZ) ===="

ROM_DIR=003; ROM_FILE=langrisser2.bin; ROMSRC=build/_exp/langrisser2.bin
[ -f "$ROMSRC" ] || { echo "FATAL 缺 $ROMSRC"; exit 1; }

# ---- ① 用 CGM_UPGRADE=sram 重编产物（含 SRAM）----
echo "=== ① 重编产物（CGM_UPGRADE=sram）==="
rm -f build/rkgame.sram.elf
CC_ARM="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null) cc"
[ -n "$(command -v zig 2>/dev/null)" ] && CC_ARM="zig cc"
CGM_UPGRADE=sram WINROOT="/sdcard/rk" CC="$CC_ARM" PY=python3 sh tools/link_audit.sh report/link_audit_sram.txt > /tmp/r461_build.log 2>&1 \
  && echo "link_audit OK" || { echo "[warn] link_audit 非零（对象仍可能已产出）"; tail -5 /tmp/r461_build.log; }
# link_audit 产出 build/obj/*.o（含 sram_persist.o）；再 link_full 出 ELF
CGM_UPGRADE=sram WINROOT="/sdcard/rk" CC="$CC_ARM" PY=python3 sh tools/link_full.sh build/rkgame.sram.elf >> /tmp/r461_build.log 2>&1 \
  && echo "link_full OK sha=$(sha256sum build/rkgame.sram.elf 2>/dev/null | cut -c1-16)" || { echo "FATAL link_full"; tail -10 /tmp/r461_build.log; exit 1; }
# 验证 SRAM 符号确实编入
nm build/rkgame.sram.elf 2>/dev/null | grep -cE "cgm_sram" | sed 's/^/cgm_sram 符号数=/'

# ---- 环境 ----
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/
rm -f "$RD/MANIFEST.sha256"
mkdir -p report/stublib report/drmstublib report/alsastublib
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || true
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r461_shim.so >/dev/null 2>&1 || { echo "FATAL shim"; exit 1; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"

setup_env() {
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/"$ROM_DIR" /sdcard/cubegm/states/"$ROM_DIR"
  mkdir -p "/sdcard/$ROM_DIR"
  cp -f "$ROMSRC" "/sdcard/$ROM_DIR/$ROM_FILE"
  [ -f "golden/sdcard_min/$ROM_DIR.dat" ] && cp -f "golden/sdcard_min/$ROM_DIR.dat" "/sdcard/$ROM_DIR/$ROM_DIR.dat"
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
  python3 - "$ROM_DIR/$ROM_FILE" << 'PYEOF'
import zipfile, struct, sys
entry=sys.argv[1]
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', entry.encode())
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
}

run_side() {
  TAG=$1; SRC=$2; PASS=$3
  setup_env
  cp -f "$SRC" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r461_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log
  # ★ 第二遍隔离（R256）：删 .sav 留 .srm，让 core 走干净 retro_load_game（才建立 SRAM 并读回 .srm）
  if [ "$PASS" = "2" ]; then rm -f /sdcard/cubegm/saves/"$ROM_DIR"/*.sav; fi
  ( cd /sdcard/cubegm && timeout 45 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r461_so_${TAG}_p${PASS}.txt 2> /tmp/r461_se_${TAG}_p${PASS}.txt )
  echo "  [$TAG pass$PASS] exit=$?"
  echo "  [$TAG pass$PASS] saves 目录:"; ls -la /sdcard/cubegm/saves/"$ROM_DIR"/ 2>/dev/null | sed 's/^/    /'
  echo "  [$TAG pass$PASS] .srm strace 访问（读回证据=O_RDONLY）:"
  grep -aE "\.srm" /tmp/r461_se_${TAG}_p${PASS}.txt 2>/dev/null | grep -aE "openat|O_RDONLY|O_WRONLY|O_RDWR|fopen" | head -5 | sed 's/^/    /'
  echo "  [$TAG pass$PASS] debug.log SRAM/save 关键行:"
  grep -aE "SaveDefaultState|retro_save_state|sram|SRAM|\.srm|LoadDefaultState|retro_load" /sdcard/cubegm/debug.log 2>/dev/null | head -8 | sed 's/^/    /'
}

echo "=== ② 第一遍：rebuild（sram 产物）跑游戏 ⇒ 产生 .srm ==="
run_side rebuild build/rkgame.sram.elf 1
echo "=== ③ 第二遍：rebuild 删 .sav 留 .srm ⇒ 读回 .srm ==="
run_side rebuild build/rkgame.sram.elf 2
echo "=== ④ 对照：factory（原厂）第一遍 ⇒ 是否也产生 .srm ==="
run_side factory golden/factory.rkgame.bin 1

echo "==== R461 SRAM verify end $(date -u +%FT%TZ) ===="