#!/bin/bash
# R462: SRAM 端到端验证（严格复现历史终极判据 R333/第26-27轮）
# 判据：进 langrisser → 游戏内存档 → 退出 → 再进 → CONTINUE/存档在
#       + trace [sram] load/flush ...(16384) + 退出后无 SIGSEGV
# 机制：TWOPASS（t13 R256 隔离）——第一遍跑游戏触发存档落盘 .srm；第二遍删 .sav 留 .srm 验证读回。
# 红线：只用复刻侧 rkgame 文件（sram_persist.c 属 src/upgrade/ 复刻侧补充）；不重复逆向（R331 铁证已用）。
set -u
cd /sdcard/rk
echo "==== R462 SRAM 端到端验证 start $(date -u +%FT%TZ) ===="
ROM_DIR=003; ROM_FILE=langrisser2.bin; ROMSRC=build/_exp/langrisser2.bin
[ -f "$ROMSRC" ] || { echo "FATAL 缺 $ROMSRC"; exit 1; }

# ---- ① 重编含 SRAM 的产物（CGM_UPGRADE=sram，R334 原厂 save_directory 路径）----
echo "=== ① 重编产物（CGM_UPGRADE=sram）==="
rm -f build/rkgame.sram.elf
. tools/cgm_cc_probe.sh >/dev/null 2>&1 || true
# ★ R462-fix4：主链产物也用 zig（R460 同款 e1722c27 跑通 exit=124；arm-gcc 编的主链在 drmstub dumb_fill 崩 si_addr=0x40000ff8 栈地址 ⇒ 疑 arm-gcc 代码生成/栈布局问题）。
#   zig 完整路径会 CacheCheckFailed ⇒ 用 PATH 里的 zig（R460 验证可用）。
ZIG_MAIN="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null)"
[ -n "$(command -v zig 2>/dev/null)" ] && ZIG_MAIN="zig"
CC="$ZIG_MAIN cc"
[ "$ZIG_MAIN" = "zig" ] && CC="zig cc"
echo "主链编译器 = $CC"
# 全量重编（清 obj 确保最新源码）；link_audit 编 obj（含 sram_persist.o），link_full 链接
rm -rf build/obj
CGM_UPGRADE=sram WINROOT="/sdcard/rk" CC="$CC" PY=python3 sh tools/link_audit.sh report/link_audit_sram.txt > /tmp/r462_build.log 2>&1 \
  && echo "link_audit OK（obj=$(ls build/obj/*.o 2>/dev/null | wc -l)）" || { echo "[warn] link_audit 非零"; tail -5 /tmp/r462_build.log; }
CGM_UPGRADE=sram WINROOT="/sdcard/rk" CC="$CC" PY=python3 sh tools/link_full.sh build/rkgame.sram.elf >> /tmp/r462_build.log 2>&1 \
  && echo "link_full OK sha=$(sha256sum build/rkgame.sram.elf 2>/dev/null | cut -c1-16)" || { echo "FATAL link_full"; tail -12 /tmp/r462_build.log; exit 1; }
echo "cgm_sram 符号数 = $(nm build/rkgame.sram.elf 2>/dev/null | grep -cE 'cgm_sram')"
echo "unbind（R333）= $(nm build/rkgame.sram.elf 2>/dev/null | grep -cE 'cgm_sram_unbind')"

# ---- 环境 ----
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/; rm -f "$RD/MANIFEST.sha256"
mkdir -p report/stublib report/drmstublib report/alsastublib
# ★ shim/桩 必须用 zig（-target 钉 glibc 2.29；arm-gcc 会链到宿主 GLIBC_2.34 ⇒ 设备加载失败）。
#   主链产物（rkgame.sram.elf）用 arm-gcc（probe 探测）。zig 完整路径会 CacheCheckFailed ⇒ 用 PATH 里的。
ZIG_SHIM="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null)"
[ -n "$(command -v zig 2>/dev/null)" ] && ZIG_SHIM="zig"
echo "shim 编译器 = $ZIG_SHIM"
CC_ARM="$ZIG_SHIM cc"
[ "$ZIG_SHIM" = "zig" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || true
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || true
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r462_shim.so >/dev/null 2>&1 || { echo "FATAL shim"; tail -8 /tmp/r462_build.log; exit 1; }
LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
INPUT_HEX="$(grep -oE 'INPUT_HEX=([0-9a-f]{8,})' tools/cnb_t13_autorun.sh | head -1 | sed 's/INPUT_HEX=//')"

setup_env() {
  cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
  mkdir -p /sdcard/cubegm/saves/"$ROM_DIR" /sdcard/cubegm/states/"$ROM_DIR" /sdcard/"$ROM_DIR"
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
}

run_pass() {
  PASS=$1; KEEP_SAV=$2
  setup_env
  cp -f build/rkgame.sram.elf /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r462_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log
  # ★ 第二遍隔离（R256）：删 .sav 留 .srm，让 core 走干净 retro_load_game（SRAM 读回才不被 savestate 掩盖）
  if [ "$PASS" = "2" ]; then rm -f /sdcard/cubegm/saves/"$ROM_DIR"/*.sav; fi
  ( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      -E CGM_INPUT_HEX="$INPUT_HEX" -E CGM_INPUT_FILL=65536 \
      -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 -E CGM_ABI_PROBE=1 \
      -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 \
      /sdcard/cubegm/rkgame > /tmp/r462_so_p$PASS.txt 2> /tmp/r462_se_p$PASS.txt )
  echo "  [pass$PASS] exit=$?"
  echo "  [pass$PASS] saves/$ROM_DIR/:"; ls -la /sdcard/cubegm/saves/"$ROM_DIR"/ 2>/dev/null | sed 's/^/    /'
  echo "  [pass$PASS] .srm strace（写=O_WRONLY/O_CREAT，读=O_RDONLY）:"
  grep -aE "\.srm" /tmp/r462_se_p$PASS.txt 2>/dev/null | grep -aE "openat|O_" | head -6 | sed 's/^/    /'
  echo "  [pass$PASS] debug.log [sram] 关键行:"
  grep -aE "\[sram\]|SRAM|SaveDefaultState|retro_save_state|flush|load" /sdcard/cubegm/debug.log 2>/dev/null | head -10 | sed 's/^/    /'
  echo "  [pass$PASS] 崩溃检查（SIGSEGV=139 / 野指针）:"
  grep -acE "SIGSEGV|Segmentation" /tmp/r462_se_p$PASS.txt 2>/dev/null | sed 's/^/    SIGSEGV计数=/'
}

echo "=== ② 第一遍：跑游戏（触发存档落盘 .srm）==="
run_pass 1 keep
echo "=== ③ 第二遍：删 .sav 留 .srm ⇒ 验证读回（CONTINUE/存档在）==="
run_pass 2 keep
echo "=== ④ .srm 产物核验 ==="
SRM=/sdcard/cubegm/saves/"$ROM_DIR"/langrisser2.srm
if [ -f "$SRM" ]; then
  echo "  .srm 存在：size=$(stat -c%s "$SRM") B sha256=$(sha256sum "$SRM" | cut -c1-16)"
  echo "  ★ 判据：16384 B = MD SRAM 正确容量"
else
  echo "  ★ .srm 未产生（存档点未触发或 flush 未执行）"
fi
echo "==== R462 end $(date -u +%FT%TZ) ===="