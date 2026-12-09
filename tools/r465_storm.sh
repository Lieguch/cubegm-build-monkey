#!/bin/bash
# R465: 诊断版写风暴实机验证（用户提醒：写风暴会造成日志损坏不可读）
# 判据（R332 第 25 轮验收）：连续运行 >5 分钟不崩 + trace.log 完整不写坏 + 尾部 ## SUMMARY 不被写风暴放大
# 机制：诊断版 efc30ea5 跑 langrisser2 menu 模式 360s（6 分钟），检查 _diag/ 日志产出与完整性
set -u
cd /sdcard/rk
echo "==== R465 写风暴验证 start $(date -u +%FT%TZ) ===="
ROM_DIR=003; ROM_FILE=langrisser2.bin; ROMSRC=build/_exp/langrisser2.bin
[ -f "$ROMSRC" ] || { echo "FATAL 缺 $ROMSRC"; exit 1; }
[ -f build/rkgame.diag ] || { echo "FATAL 缺诊断版（先跑 r464）"; exit 1; }
echo "诊断版 sha=$(sha256sum build/rkgame.diag | cut -c1-16)"

# 环境
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"
# 桩（zig 编，R462 教训）
mkdir -p report/stublib report/drmstublib report/alsastublib
ZIG="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null)"
[ -n "$(command -v zig 2>/dev/null)" ] && ZIG="zig"
CC_ARM="$ZIG cc"; [ "$ZIG" = "zig" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || true
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r465_shim.so >/dev/null 2>&1 || { echo "FATAL shim"; exit 1; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"

# 铺环境
cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
mkdir -p /sdcard/cubegm/saves/"$ROM_DIR" /sdcard/cubegm/states/"$ROM_DIR" /sdcard/"$ROM_DIR" /sdcard/cubegm/_diag
cp -f "$ROMSRC" "/sdcard/$ROM_DIR/$ROM_FILE"
[ -f "golden/sdcard_min/$ROM_DIR.dat" ] && cp -f "golden/sdcard_min/$ROM_DIR.dat" "/sdcard/$ROM_DIR/$ROM_DIR.dat"
python3 - << 'PYEOF'
import re,zipfile,struct
p="/sdcard/cubegm/setting.xml"
d=open(p,"rb").read().decode("utf-8","replace")
d2=re.sub(r'<autorun[^>]*/>','<autorun file="" driver="" />',d,count=1)
d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1) if "<logfile>" in d2 else d2.replace("<config>","<logfile>/sdcard/cubegm/debug.log</logfile><config>",1)
open(p,"wb").write(d2.encode())
with zipfile.ZipFile("/sdcard/root.dat","w",zipfile.ZIP_DEFLATED) as z: z.writestr("fileinfo.txt","003/langrisser2.bin".encode())
m=bytearray(open("/sdcard/cubegm/menu.log","rb").read())
struct.pack_into("<I",m,0,0);struct.pack_into("<I",m,284,0);struct.pack_into("<I",m,288,0)
open("/sdcard/cubegm/menu.log","wb").write(bytes(m))
PYEOF
# cfg.ini（诊断仪日志级别 3=最全）
printf 'level = 3\n' > /sdcard/cubegm/_diag/cfg.ini

cp -f build/rkgame.diag /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
cp -f /tmp/r465_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
rm -f /sdcard/cubegm/debug.log /sdcard/cubegm/_diag/trace.log /sdcard/cubegm/_diag/crash.txt

echo "=== 跑诊断版 360s（6 分钟，>R332 验收的 5 分钟）==="
( cd /sdcard/cubegm && timeout 360 qemu-arm-static -L "$RD" -cpu cortex-a7 \
    -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so -E LD_LIBRARY_PATH="$LIBP" \
    -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
    -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
    -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
    -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
    -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
    /sdcard/cubegm/rkgame > /tmp/r465_stdout.txt 2> /tmp/r465_stderr.txt )
echo "exit=$?（124=360s 超时仍在跑=未崩；139=SIGSEGV 崩）"

echo "=== _diag/ 日志产出 ==="
ls -la /sdcard/cubegm/_diag/ 2>/dev/null | sed 's/^/  /'
echo "=== trace.log 完整性（R332 判据：完整不写坏 + 尾部 SUMMARY）==="
TL=/sdcard/cubegm/_diag/trace.log
if [ -f "$TL" ]; then
  echo "  trace.log size=$(stat -c%s "$TL") B lines=$(wc -l < "$TL")"
  echo "  --- 头 5 行 ---"; head -5 "$TL" | sed 's/^/    /'
  echo "  --- 尾 8 行（看 ## SUMMARY 是否完整）---"; tail -8 "$TL" | sed 's/^/    /'
  echo "  --- 写坏检查（二进制垃圾/截断行）---"
  # 写坏特征：大量不可打印字符 / 行尾无换行的残行
  bad=$(grep -acP '[\x00-\x08\x0e-\x1f]' "$TL" 2>/dev/null || echo 0)
  echo "  含控制字符的行数=$bad（应为 0 或极少）"
else
  echo "  ★ trace.log 未产生"
fi
echo "=== crash.txt（若崩了才有）==="
[ -f /sdcard/cubegm/_diag/crash.txt ] && { echo "  ★ 有 crash.txt（崩了）:"; head -10 /sdcard/cubegm/_diag/crash.txt | sed 's/^/    /'; } || echo "  无 crash.txt（未崩=好）"
echo "==== R465 end $(date -u +%FT%TZ) ===="