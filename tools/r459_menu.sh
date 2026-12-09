#!/bin/bash
# R459: menu 模式跑批（InstaBox）——走 filelist 映射（用户目标 A）
# 机制 = tools/cnb_t13_autorun.sh MODE=menu 分支（R241/R246/R247 实证）：
#   ① root.dat（ZIP 含 fileinfo.txt）首项 = 被测 ROM ⇒ 菜单索引 0 = 该 ROM
#   ② menu.log 置 state=0 idx284=0 idx288=0 ⇒ main_Menu 直接停在第 0 项
#   ③ 按键注入（CGM_INPUT_HEX）模拟手柄按下"选择"⇒ 进入游戏
#   ④ key2 seed（OpenZipU 依赖 key2 EoCD 签名，R237）+ USB 手柄身份（20bc:5500:0111）
# 先跑原厂（golden/factory.rkgame.bin）验证环境；环境正常后再跑复刻侧。
set -u
cd /sdcard/rk
echo "==== R459 menu start $(date -u +%FT%TZ) ===="
SIDE="${SIDE:-factory}"     # factory | rebuild
ROM_ENTRY="${ROM_ENTRY:-003/langrisser2.bin}"   # 菜单选中的 ROM
ROM_DIR="${ROM_ENTRY%%/*}"; ROM_FILE="${ROM_ENTRY##*/}"
echo "SIDE=$SIDE ROM_ENTRY=$ROM_ENTRY"

# ---- 环境（r456/r458 同款）----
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
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r459_shim.so >/dev/null 2>&1 \
  && echo "shim OK $(wc -c < /tmp/r459_shim.so) B" || { echo "FATAL shim"; exit 1; }
cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
mkdir -p /sdcard/cubegm/saves/"$ROM_DIR" /sdcard/cubegm/states/"$ROM_DIR"

# ---- ROM 布置（源：build/_exp/romtest/ 或 build/_exp/）----
ROMSRC=""
for d in build/_exp/romtest build/_exp; do
  [ -f "$d/$ROM_FILE" ] && ROMSRC="$d/$ROM_FILE" && break
done
[ -n "$ROMSRC" ] || { echo "FATAL 缺 $ROM_FILE（查 build/_exp/romtest/ 与 build/_exp/）"; exit 1; }
mkdir -p "/sdcard/$ROM_DIR"
cp -f "$ROMSRC" "/sdcard/$ROM_DIR/$ROM_FILE"
# 缩略图包（真机 /sdcard/NNN/NNN.dat；缺它 mui_menu 每帧重试 open fail 刷屏）
[ -f "golden/sdcard_min/$ROM_DIR.dat" ] && cp -f "golden/sdcard_min/$ROM_DIR.dat" "/sdcard/$ROM_DIR/$ROM_DIR.dat"
echo "ROM: /sdcard/$ROM_DIR/$ROM_FILE sha=$(sha256sum "/sdcard/$ROM_DIR/$ROM_FILE" | cut -c1-16) size=$(stat -c%s "/sdcard/$ROM_DIR/$ROM_FILE")"

# ---- setting.xml：autorun 置空（走 main_Menu）+ logfile ----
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
print('AUTORUN_EMPTY_OK', '<autorun file="" driver="" />' in d2)
PYEOF

# ---- root.dat 首项 = 被测 ROM + menu.log 置 state=0 idx=0 ----
python3 - "$ROM_ENTRY" << 'PYEOF'
import zipfile, struct, sys, os
entry=sys.argv[1]
data=entry.encode()
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', data)
print('ROOTDAT_WROTE', os.path.getsize('/sdcard/root.dat'), 'entry=', entry)
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0)      # 菜单状态 0=mui_menu
struct.pack_into('<I',d,284,0)    # 选中行
struct.pack_into('<I',d,288,0)    # 选中列
open(p,'wb').write(bytes(d))
print('MENULOG_PATCHED size=%d state=0 idx284=0 idx288=0' % len(d))
PYEOF

# ---- 被测二进制 ----
if [ "$SIDE" = "factory" ]; then SRC=golden/factory.rkgame.bin; else SRC=build/rkgame.rebuilt.elf; fi
cp -f "$SRC" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
cp -f /tmp/r459_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
rm -f /sdcard/cubegm/debug.log
echo "被测 sha=$(sha256sum "$SRC" | cut -c1-16)"

# ---- 跑（menu 模式：按键注入 + key2 seed + USB 手柄）----
# 位映射（buttontoi + 18 字段表）：A=0x2000(btn6)；js_event = time(4)|value(2)|type(1)|number(1)
# 按下 0000000001000600 / 松开 0000000000000600；FILL 让按键覆盖整个窗口
# ★ 直接复用 t13 实测有效的完整按键序列（多键遍历 + A/TL1/TR1 交替；自拼格式曾导致按键不触发）
INPUT_HEX="00000000010001000000000000000100000000000100010100000000000001010000000001000102000000000000010200000000010001030000000000000103000000000100010400000000000001040000000001000105000000000000010500000000010001060000000000000106000000000100010700000000000001070000000001000108000000000000010800000000010001090000000000000109000000000100010a000000000000010a000000000100010b000000000000010b0000000001000106000000000100010700000000010001060000000001000107000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107"
INPUT_FILL=65536
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
( cd /sdcard/cubegm && timeout 90 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
    -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
    -E LD_LIBRARY_PATH="$LIBP" \
    -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
    -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
    -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL="$INPUT_FILL" \
    -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
    -E CGM_ABI_PROBE=1 \
    -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
    /sdcard/cubegm/rkgame > /tmp/r459_stdout.txt 2> /tmp/r459_stderr.txt )
echo "exit=$?"

# ---- 证据抽取 ----
echo "==== debug.log ===="
[ -f /sdcard/cubegm/debug.log ] && cat /sdcard/cubegm/debug.log | head -40 || echo "无 debug.log"
echo "==== stdout 关键行 ===="
grep -aE 'use .* to run|unsupport|run_game|main_Menu|root_path|find .*zip|mui_|SeletEmuCore|core|PlaySound|audio|sound' /tmp/r459_stdout.txt 2>/dev/null | head -20
echo "==== stdout 尾 15 行 ===="
tail -15 /tmp/r459_stdout.txt 2>/dev/null
echo "==== stderr 关键行（abiprobe/drmstub/sfc/audio）===="
grep -aE 'abiprobe|frame#|snd_pcm|alsa|drmstub.*fail|sfc cmd|SUMMARY' /tmp/r459_stderr.txt 2>/dev/null | head -12
echo "==== saves/states ===="
find /sdcard/cubegm/saves /sdcard/cubegm/states -type f 2>/dev/null | head -8
echo "==== R459 end $(date -u +%FT%TZ) ===="