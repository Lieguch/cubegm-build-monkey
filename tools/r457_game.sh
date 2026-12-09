#!/bin/bash
# R457: 游戏内阶段实跑（InstaBox）——autorun 1941.zip 直达 run_game
# 机制 = tools/cnb_t13_autorun.sh 的 autorun 分支（R241 实证：main() autorunfile 非空 ⇒
# 直接 autorun() → run_game()，绕过菜单/按键/root.dat），适配 InstaBox 路径。
# 三侧同跑：factory（原厂）/ rebuild（复刻，最新产物）/ control（原厂复跑，确定性对照）
set -u
cd /sdcard/rk
echo "==== R457 start $(date -u +%FT%TZ) ===="

# 1. 最新复刻产物（必须已含 R456 修复链）
[ -f build/rkgame.rebuilt.elf ] || { echo "FATAL 缺 build/rkgame.rebuilt.elf（先跑 r456_run.sh 或 link_full.sh）"; exit 1; }
echo "ours    sha256_16 = $(sha256sum build/rkgame.rebuilt.elf | cut -c1-16)  size=$(stat -c%s build/rkgame.rebuilt.elf)"
echo "factory sha256_16 = $(sha256sum golden/factory.rkgame.bin | cut -c1-16)"

# 2. ROM 布置（R457-fix3：参数化 ROM_FILE——1941.zip(neogeo,SD_min缺core) 或 92barcelona.zip(MD,SD_min有libemu_md)）
ROM_FILE="${ROM_FILE:-1941.zip}"
if [ ! -f "build/_exp/$ROM_FILE" ]; then echo "FATAL 缺 build/_exp/$ROM_FILE"; exit 1; fi
mkdir -p "/sdcard/$(dirname "$(echo "$ROM_FILE" | sed 's|/.*||')")"
case "$ROM_FILE" in
  1941.zip)        ROM_DIR=000 ;;
  92barcelona.zip) ROM_DIR=003 ;;
  *)               ROM_DIR=000 ;;
esac
mkdir -p "/sdcard/$ROM_DIR"
cp -f "build/_exp/$ROM_FILE" "/sdcard/$ROM_DIR/$ROM_FILE"
echo "ROM: $ROM_FILE -> /sdcard/$ROM_DIR/ sha=$(sha256sum "/sdcard/$ROM_DIR/$ROM_FILE" | cut -c1-16) size=$(stat -c%s "/sdcard/$ROM_DIR/$ROM_FILE")"

# 3. 最小环境 + 设备 sysroot（r456 同款）
RT=/tmp/arm-root; RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/
rm -f "$RD/MANIFEST.sha256"
mkdir -p /sdcard/cubegm/saves/000 /sdcard/cubegm/states/000
cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
mkdir -p /sdcard/cubegm/saves/000 /sdcard/cubegm/states/000

# 4. setting.xml patch：autorun 直达 1941 + logfile 绝对路径（t13 同款逻辑）
python3 - << 'PYEOF'
import re, os
ROM_FILE=os.environ.get("ROM_FILE","1941.zip"); ROM_DIR=os.environ.get("ROM_DIR","000")
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
target='<autorun file="/sdcard/%s/%s" driver="" />' % (ROM_DIR, ROM_FILE)
d2=re.sub(r'<autorun[^>]*/>',target,d,count=1)
if d2==d:
    d2=d.replace('</savestatehotkey>','</savestatehotkey>'+target,1)
if '<logfile>' in d2:
    d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else:
    d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode('utf-8'))
print('AUTORUN_SET_OK', target in d2, '<logfile>/sdcard/cubegm/debug.log</logfile>' in d2)
PYEOF
grep -o 'autorun file="[^"]*"' /sdcard/cubegm/setting.xml | head -1

# 5. 三桩 + /dev/dri 假设备（t13 同款）
mkdir -p report/stublib report/drmstublib report/alsastublib
CC_ARM="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null) cc"
[ -n "$(command -v zig 2>/dev/null)" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || echo "[warn] kms 桩"
if ! CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh report/drmstublib >/tmp/r457_drm_stub.log 2>&1; then
  echo "[warn] drm 桩构建 rc=$?；但旧桩若在则沿用（见下方桩清单）"
  tail -5 /tmp/r457_drm_stub.log
fi
[ -f report/drmstublib/libdrm.so.2 ] || { echo "FATAL 无 drm 桩"; exit 1; }
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || echo "[warn] alsa 桩"
# ★ /dev/dri 无需真实节点：guest shim(fake_mem.c DEV_PREFIX) 把 /dev/dri/* open 重定向到 /dev/zero。
#   InstaBox 无 root 无法建 /dev/dri —— 这是环境事实，不是缺陷（r456 同配置已过）。
#   （R457-fix2：删掉 `: > /dev/dri/card0` 造节点动作——bash 重定向失败先于 `|| true` 生效，
#    在 `set -u` 非交互 shell 下直接终止脚本；t13 的造节点行是 CNB 工作区有 root 才成立的。）
[ -e /dev/mem ] || { : > /dev/mem 2>/dev/null && chmod 666 /dev/mem 2>/dev/null; } || true

# 6. guest shim（R221 ABI 探针版，与 ci_qemu_behav 同款）
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r457_shim.so >/dev/null 2>&1 \
  && echo "shim OK $(wc -c < /tmp/r457_shim.so) B" || { echo "FATAL shim"; exit 1; }

# 7. 三侧跑批（autorun 模式：无按键注入、无 key2 seed——run_game 不走菜单路径）
export ROM_FILE ROM_DIR
run_one() {
  TAG=$1; SRC=$2; TIMEOUT=${3:-90}
  echo "---- $TAG sha=$(sha256sum $SRC | cut -c1-16) timeout=${TIMEOUT}s ----"
  cp -f "$SRC" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r457_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log
  LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
  ( cd /sdcard/cubegm && timeout $TIMEOUT qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      /sdcard/cubegm/rkgame > /tmp/r457_stdout_$TAG.txt 2> /tmp/r457_stderr_$TAG.txt )
  echo "  exit=$?"
  echo "  debug.log: $([ -f /sdcard/cubegm/debug.log ] && wc -c < /sdcard/cubegm/debug.log || echo '无') B"
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log /tmp/r457_debug_$TAG.log
}

run_one factory golden/factory.rkgame.bin 90
run_one rebuild build/rkgame.rebuilt.elf 90
run_one control golden/factory.rkgame.bin 90

# 8. 游戏内证据抽取（三侧）
for TAG in factory rebuild control; do
  echo "==== [$TAG] stdout 关键行 ===="
  grep -aE 'use .* to run|unsupport|run_game|autorun|RomName|FBA_|CPS|open .*fail|Exit fba' /tmp/r457_stdout_$TAG.txt 2>/dev/null | head -12
  echo "==== [$TAG] debug.log 全文 ===="
  cat /tmp/r457_debug_$TAG.log 2>/dev/null | head -30
  echo "==== [$TAG] stderr 关键行（drmstub/audio/sfc）===="
  grep -aE 'abiprobe|frame#|snd_pcm|alsa|drmstub.*fail|sfc cmd|ROM Size' /tmp/r457_stderr_$TAG.txt 2>/dev/null | head -10
  echo "==== [$TAG] 事件统计 ===="
  grep -ac "drmstub" /tmp/r457_stderr_$TAG.txt 2>/dev/null | sed 's/^/  drmstub行数=/'
  grep -ac "abiprobe" /tmp/r457_stderr_$TAG.txt 2>/dev/null | sed 's/^/  abiprobe行数=/'
done
echo "==== R457 end $(date -u +%FT%TZ) ===="