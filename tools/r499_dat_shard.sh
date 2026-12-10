#!/bin/bash
# R499: 真机 000.dat 双分片缺失的 QEMU 构造实验
# 背景: 35轮真机日志证明用户 SD 的 000.dat 2850+条目无任何 _001.raw，
#       core(libemu_fba.so 原厂) 需 _000(主程序)+_001(图形)双分片 → 无限重试卡死。
# 本实验在 QEMU 构造同型 dat 复现, 证明「残缺 dat ⇒ 同样行为」(复刻侧无罪的自证)。
# 对照组: 含 _000+_001 的完整 dat ⇒ 应能加载。
set -u
cd /sdcard/rk

RD=/tmp/arm-root-device
[ -d "$RD/usr" ] || { rm -rf "$RD"; mkdir -p "$RD"; cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"
[ -f /tmp/r460_shim.so ] || CC="zig cc" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r460_shim.so >/dev/null 2>&1

run_case() {
  local tag="$1" mode="$2"   # mode=partial(只_000) | full(_000+_001)
  echo "==== [$tag] mode=$mode ===="
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/ARCADE /sdcard/000
  # 构造 dat
  python3 - "$mode" << 'PYEOF'
import zipfile, sys
mode = sys.argv[1]
blob = bytes(range(256)) * 4096          # 1MB 假内容 (Find 阶段不解内容, 够用)
with zipfile.ZipFile('/sdcard/000/000.dat', 'w', zipfile.ZIP_STORED) as z:
    z.writestr('1941_000.raw', blob)
    if mode == 'full':
        z.writestr('1941_001.raw', blob)
print('dat built:', mode)
PYEOF
  # root.dat 首项 = 被测 dat + menu.log 置 0
  python3 - << 'PYEOF'
import zipfile, struct
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', b'000/000.dat')
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0); struct.pack_into('<I',d,284,0); struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
PYEOF
  cp -f build/rkgame.rebuilt.elf /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  rm -f /sdcard/cubegm/debug.log
  ( cd /sdcard/cubegm && timeout 45 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
      -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r499_so_${tag}.txt 2> /tmp/r499_se_${tag}.txt )
  local ex=$?
  # 证据
  local sz=0; [ -f /sdcard/cubegm/debug.log ] && sz=$(wc -c < /sdcard/cubegm/debug.log)
  local unsup=$(grep -ac "unsupport" /sdcard/cubegm/debug.log 2>/dev/null)
  local load=$(grep -ac "Loading" /sdcard/cubegm/debug.log 2>/dev/null)
  local run=$(grep -acE "mui_run_game|run_game" /sdcard/cubegm/debug.log 2>/dev/null)
  local zn=$(grep -ac "ZIPNAME" /tmp/r499_se_${tag}.txt 2>/dev/null)
  local zn0=$(grep -acE 'want="1941_001.raw".*cmp=0' /tmp/r499_se_${tag}.txt 2>/dev/null)
  local zn00=$(grep -acE 'want="1941_000.raw".*cmp=0' /tmp/r499_se_${tag}.txt 2>/dev/null)
  echo "RESULT|$tag|$mode|exit=$ex|dbg=${sz}B|run_game=$run|unsupport=$unsup|loading=$load|zipname=$zn|z000match=$zn00|z001match=$zn0"
}

run_case A-partial partial
run_case B-full   full
echo "==== R499 end $(date -u +%FT%TZ) ===="