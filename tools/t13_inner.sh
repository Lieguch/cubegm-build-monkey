#!/bin/bash
# ★ 由 tools/cnb_t13_autorun.sh 第148-行内层脚本**原样提取**（R236-R248 已验证内核，不做任何环境重写）
#   差异仅：① 本地执行（无 ssh 包装）② PROJ/SC/LIBP/INPUT_HEX 等由调用方 env 传入
#   纪律：重放已验证内核 ≠ 重写环境细节（R320 教训：手搓=重新踩 R127/R236 的坑）
set -u
      "set -u
       for d in /workspace/1to1 /workspace; do [ -d \"\$d/tools\" ] && PROJ=\$d && break; done
       PROJ=\${PROJ:-}; L=/tmp/t13.log
       { echo \"PROJ=\$PROJ\"; date -u; } > \$L
       echo \"RUN-NONCE=$NONCE\" >> \$L
       echo \"REBUILD=$REBUILD FACTORY=$FACTORY UP_SET=$UP_SET MODE=$MODE TWOPASS=$TWOPASS CGM_UPGRADE=$CGM_UPGRADE\" >> \$L
       [ -n \"\$PROJ\" ] || { echo 'PROJ 未找到'; exit 9; }
       cd \"\$PROJ\" || exit 9
       mkdir -p build report build/_exp
       tar xzf - --no-same-owner 2>>\$L || echo '  (无上传流，沿用工作区已有文件)' >> \$L

       echo '=== 依赖 ===' >> \$L
       # ★ 新工作区里 workspace 自身的 apt 可能仍在跑（update 持 lists/lock、install 持 dpkg/lock）。
       #   两个锁都要等，且新工作区首次 init 可能跑 2~3 分钟 ⇒ 耐心拉到 40 次×10s。
       _wait_apt() {
         _n=0
         while [ \$_n -lt 40 ]; do
           _busy=0
           [ -e /var/lib/apt/lists/lock ] && { fuser /var/lib/apt/lists/lock >/dev/null 2>&1 && _busy=1; }
           [ -e /var/lib/dpkg/lock-frontend ] && { fuser /var/lib/dpkg/lock-frontend >/dev/null 2>&1 && _busy=1; }
           [ -e /var/lib/dpkg/lock ] && { fuser /var/lib/dpkg/lock >/dev/null 2>&1 && _busy=1; }
           [ \$_busy = 0 ] && return 0
           echo "  等 apt 锁释放（第 \$_n 次）" >> \$L
           _n=\$((_n+1)); sleep 10
         done
         echo "  !! apt 锁 400s 未释放 ⇒ 强杀挂起的 apt-get" >> \$L
         fuser -k /var/lib/apt/lists/lock >/dev/null 2>&1 || true
         fuser -k /var/lib/dpkg/lock-frontend >/dev/null 2>&1 || true
         sleep 5
       }
       _wait_apt
       (DEBIAN_FRONTEND=noninteractive dpkg --configure -a) >>\$L 2>&1 || true
       apt-get clean >>\$L 2>&1 || true
       rm -rf /var/cache/apt/archives >>\$L 2>&1 || true
       mkdir -p /var/cache/apt/archives/partial >>\$L 2>&1 || true
       Q=\$(command -v qemu-arm-static || true)
       if [ -z \"\$Q\" ]; then
         (DEBIAN_FRONTEND=noninteractive apt-get update -qq && \
          DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --reinstall qemu-user-static) >>\$L 2>&1 || true
         Q=\$(command -v qemu-arm-static || command -v qemu-arm || true)
       fi
       echo \"qemu=\$Q\" >> \$L
       [ -n \"\$Q\" ] || { echo '★★ 装不上 qemu'; exit 11; }
       # ★ 2026-10-22 实测：CNB 极简镜像**没有 bzip2** ⇒ bootlin63.tar.bz2 解压直接失败
       #   （远端报 tar child: bzip2: Cannot exec）⇒ 必须补装，否则整条重编链 fail-closed。
       #   ★ 本行**不许写反引号**：本文件是双引号字面量，反引号会被本地 shell 先做命令替换。
       if ! command -v bzip2 >/dev/null 2>&1; then
         (DEBIAN_FRONTEND=noninteractive apt-get install -y -qq bzip2 xz-utils) >>\$L 2>&1 || true
       fi
       echo \"bzip2=\$(command -v bzip2 || echo 缺)\" >> \$L

       ZIG=\$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),\"zig\"))' 2>/dev/null || true)
       if [ -z \"\$ZIG\" ] || [ ! -x \"\$ZIG\" ]; then
         python3 -m pip install -q --break-system-packages ziglang >>\$L 2>&1 || true
         ZIG=\$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),\"zig\"))' 2>/dev/null || true)
       fi
       echo \"zig=\${ZIG:-缺}\" >> \$L
       SC=\"\${ZIG:-} cc\"; [ -n \"\${ZIG:-}\" ] || SC=arm-linux-gnueabihf-gcc

       if [ \"$REBUILD\" = \"1\" ]; then
         echo '=== ★ 全量重编（清掉全部缓存；纪律：过期 .o = 静默错误结论）===' >> \$L
         rm -rf build/obj build/upstream
         CC=\"\$SC\" PY=python3 CGM_UPGRADE=$CGM_UPGRADE sh tools/link_audit.sh report/link_audit.txt >>\$L 2>&1 \
           || echo '  [warn] link_audit 非零（对象仍可能已产出）' >> \$L
         echo \"  obj 数=\$(ls build/obj/*.o 2>/dev/null | wc -l)\" >> \$L
         CC=\"\$SC\" PY=python3 sh tools/build_upstream.sh build/upstream >>\$L 2>&1 \
           || echo '  ** UPSTREAM-FAIL' >> \$L
         PY=python3 sh tools/link_full.sh build/rkgame.rebuilt.elf >>\$L 2>&1 \
           || echo '  ** LINK-FAIL' >> \$L
         ls -la build/rkgame.rebuilt.elf >>\$L 2>&1 || true
         echo \"  new ELF sha=\$(sha256sum build/rkgame.rebuilt.elf 2>/dev/null | cut -c1-16)\" >> \$L
         if [ -n \"\$(command -v arm-linux-gnueabihf-objdump || true)\" ]; then
           echo '  --- FBA_Load 的 sprintf 是否 4 参（看 bl 前是否有 r3 赋值）---' >> \$L
         fi
       fi

       echo '=== 设备真 sysroot /arm-root-device ===' >> \$L
       rm -rf /arm-root-device; mkdir -p /arm-root-device
       cp -a golden/device_rootfs_min/. /arm-root-device/ 2>>\$L
       rm -f /arm-root-device/MANIFEST.sha256
       [ -e /arm-root-device/lib/ld-linux-armhf.so.3 ] || ln -sf ld-2.29.so /arm-root-device/lib/ld-linux-armhf.so.3

       echo '=== 铺 /sdcard/cubegm + ROM ===' >> \$L
       rm -rf /sdcard/cubegm; mkdir -p /sdcard/cubegm
       cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>>\$L || true
       # ★ 真机 SD 上有 saves/<NNN> 目录；缺它则 retro_save_state 的 fopen("wb") 静默失败（R247 实测）
       mkdir -p /sdcard/cubegm/saves/000 /sdcard/cubegm/saves/ARCADE \
                /sdcard/cubegm/states/000 /sdcard/cubegm/states/ARCADE
       mkdir -p /sdcard/000
       if [ -f build/_exp/1941.zip ]; then cp -f build/_exp/1941.zip /sdcard/000/1941.zip; fi
       # ★ 缩略图包：真机 /sdcard/000/000.dat（240 MB）；缺它 mui_menu 每帧重试 open fail 刷屏
       if [ -f build/_exp/000.dat ]; then cp -f build/_exp/000.dat /sdcard/000/000.dat; fi
       echo \"  core 数=\$(ls /sdcard/cubegm/cores/*.so 2>/dev/null | wc -l)  ROM=\$(wc -c < /sdcard/000/1941.zip 2>/dev/null || echo 0) B\" >> \$L

       echo '=== setting.xml：autorun 1941 + logfile 绝对路径 ===' >> \$L
       if [ \"$MODE\" = \"menu\" ]; then
         echo '  MODE=menu ⇒ **保持 autorun 为空**（否则绕过 main_Menu）' >> \$L
         python3 - <<'PYEOF' >> \$L 2>&1
import re
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file=\"\" driver=\"\" />',d,count=1)
if '<logfile>' in d2: d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else: d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode('utf-8'))
print('AUTORUN_EMPTY_OK',('<autorun file=\"\" driver=\"\" />' in d2),('/sdcard/cubegm/debug.log' in d2))
PYEOF
       else
         python3 - <<'PYEOF' >> \$L 2>&1
import re
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
d2=re.sub(r'<autorun[^>]*/>','<autorun file=\"/sdcard/000/1941.zip\" driver=\"\" />',d,count=1)
if d2==d: d2=d.replace('</savestatehotkey>','</savestatehotkey><autorun file=\"/sdcard/000/1941.zip\" driver=\"\" />',1)
if '<logfile>' in d2: d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else: d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode('utf-8'))
print('AUTORUN_SET_OK',('/sdcard/000/1941.zip' in d2),('/sdcard/cubegm/debug.log' in d2))
PYEOF
       fi

       if [ \"$MODE\" = \"menu\" ]; then
         echo \"  ROM_ENTRY=$ROM_ENTRY\" >> \$L
         if [ \"$ROM_DIR\" != \"000\" ]; then
           mkdir -p /sdcard/$ROM_DIR /sdcard/cubegm/saves/$ROM_DIR /sdcard/cubegm/states/$ROM_DIR
           cp -f build/_exp/roms/md_sram.bin /sdcard/$ROM_DIR/$ROM_FILE 2>>\$L || true
           cp -f golden/sdcard_min/$ROM_DIR.dat /sdcard/$ROM_DIR/$ROM_DIR.dat 2>>\$L || true
         fi
         echo '=== MODE=menu：root.dat 首项=被测 ROM + menu.log 置 state=0 idx=0 ===' >> \$L
         python3 - \"$ROM_ENTRY\" <<'PYEOF' >> \$L 2>&1
import zipfile, struct, os, sys
# ① root.dat（ZIP 内含 fileinfo.txt）；解析器分隔符含 '\\r'，单条即可 ⇒ 索引 0 = 1941
data = sys.argv[1].encode()
with zipfile.ZipFile('/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', data)
print('ROOTDAT_WROTE', os.path.getsize('/sdcard/root.dat'))
# ② menu.log：offset0=菜单状态(0=mui_menu)，offset284=选中行，offset288=选中列
p='/sdcard/cubegm/menu.log'
d=bytearray(open(p,'rb').read())
struct.pack_into('<I',d,0,0)
struct.pack_into('<I',d,284,0)
struct.pack_into('<I',d,288,0)
open(p,'wb').write(bytes(d))
print('MENULOG_PATCHED size=%d state=0 idx284=0 idx288=0'%len(d))
PYEOF
       fi

       echo '=== 三桩 ===' >> \$L
       mkdir -p report/stublib report/drmstublib report/alsastublib
       CC_ARM=\"\$SC\" sh tools/build_libkms_stub.sh    report/stublib    >>\$L 2>&1 || echo '  [warn] kms 桩' >> \$L
       CC_ARM=\"\$SC\" sh tools/build_libdrm_stub.sh    report/drmstublib >>\$L 2>&1 || echo '  [warn] drm 桩' >> \$L
       CC_ARM=\"\$SC\" sh tools/build_libasound_stub.sh report/alsastublib >>\$L 2>&1 || echo '  [warn] alsa 桩' >> \$L
       mkdir -p /dev/dri 2>/dev/null || true
       for i in 0 1; do [ -e /dev/dri/card\$i ] || : > /dev/dri/card\$i 2>/dev/null || true; done
       [ -e /dev/mem ] || { : > /dev/mem 2>/dev/null && chmod 666 /dev/mem 2>/dev/null; } || true

       echo '=== guest shim ===' >> \$L
       CC=\"\$SC\" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh report/t13_shim.so >>\$L 2>&1 \
         && echo \"  shim \$(wc -c < report/t13_shim.so) B\" >> \$L \
         || echo '  ★★ shim 构建失败' >> \$L

       echo '=== ★ 跑 autorun 1941（shim + 三桩 + strace）===' >> \$L
       if [ \"$FACTORY\" = \"1\" ]; then SRC_BIN=golden/factory.rkgame.bin; TAG=factory
       else SRC_BIN=build/rkgame.rebuilt.elf; TAG=rebuild; fi
       echo \"  被测=\$SRC_BIN TAG=\$TAG sha=\$(sha256sum \$SRC_BIN 2>/dev/null | cut -c1-16)\" >> \$L
       cp -f \$SRC_BIN /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
       cp -f report/t13_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
       rm -f /sdcard/cubegm/debug.log
       LIBP=\"\$PROJ/report/alsastublib:\$PROJ/report/drmstublib:\$PROJ/report/stublib:/arm-root-device/usr/lib:/arm-root-device/lib\"
       INPUT_HEX=
       INPUT_FILL=
       KEY2_SEED=
       USB_VID=
       USB_PID=
       USB_VER=
       if [ \"$MODE\" = \"menu\" ]; then
         # 位映射（buttontoi + 18 字段表）：A=0x2000(btn6) TL1=0x400(btn8) TR1=0x800(btn11)
         # savestatehotkey=0xC00=TL1|TR1 ⇒ btn8 与 btn11 同按（重复 down=保持）
         # js_event = time(4)|value(2)|type(1)|number(1)
         #   按下 0000000001000600 / 松开 0000000000000600；FILL 让按键覆盖整个窗口
         INPUT_HEX=00000000010001000000000000000100000000000100010100000000000001010000000001000102000000000000010200000000010001030000000000000103000000000100010400000000000001040000000001000105000000000000010500000000010001060000000000000106000000000100010700000000000001070000000001000108000000000000010800000000010001090000000000000109000000000100010a000000000000010a000000000100010b000000000000010b0000000001000106000000000100010700000000010001060000000001000107000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107
         INPUT_FILL=65536
         # ★ 菜单路径必须 seed key2：OpenZipU 依赖 key2 的 EoCD 签名（R237 定案）。
         #   /sdcard/root.dat 不以 .zip 结尾 ⇒ shim 的 key2_hook 不会自动 re-assert ⇒ 必须 SEED。
         KEY2_SEED=1
         # 让 guest 看到原厂手柄身份（对应 cubegm/20bc_5500_0111 那份真表）
         USB_VID=20bc
         USB_PID=5500
         USB_VER=0111
         # ★ 不再重写 joystick.zip（实测重写会解析卡死/不生效，见 R246）
         #   改由 shim 合成 /proc/bus/input/devices，让 guest 看到原厂 20bc:5500:0111,
         #   从而命中原厂 joystick.zip 里**已有**的 20bc_5500 表（A=btn0, TL1=btn6, TR1=btn7）
         echo \"  INPUT: A(btn6) 注入 FILL=65536\" >> \$L
       fi
       ( cd /sdcard/cubegm && timeout 40 \$Q -L /arm-root-device -cpu cortex-a7 -strace \
           -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
           -E LD_LIBRARY_PATH=\"\$LIBP\" \
           -E PATH=/arm-root-device/usr/bin:/usr/bin:/bin \
           -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
           -E CGM_INPUT_HEX=\$INPUT_HEX -E CGM_INPUT_FILL=\$INPUT_FILL \
           -E CGM_USB_VID=\$USB_VID -E CGM_USB_PID=\$USB_PID -E CGM_USB_VER=\$USB_VER \
           -E CGM_KEY2_SEED=\$KEY2_SEED -E CGM_KEY2_HOOK=\$KEY2_SEED -E CGM_KEY2_PROBE=\$KEY2_SEED \
           /sdcard/cubegm/rkgame > /tmp/t13_stdout.txt 2> /tmp/t13_stderr.txt )
       echo \"  exit=\$?\" >> \$L
       echo '  --- stderr 尾 8 行 ---' >> \$L
       tail -8 /tmp/t13_stderr.txt 2>/dev/null | sed 's/^/    /' >> \$L || true

       echo '=== debug.log ===' >> \$L
       if [ -f /sdcard/cubegm/debug.log ]; then
         echo \"  size=\$(wc -c < /sdcard/cubegm/debug.log) B\" >> \$L
         cp -f /sdcard/cubegm/debug.log /tmp/debug.log
         echo '  --- FBA_Load 关键行 ---' >> \$L
         grep -aE 'open .*fail|unsupport\.|use .* to run|Exit fba|autorun|run_game|RomName|retro_save_state|SaveDefaultState|SRAM' /sdcard/cubegm/debug.log >> \$L 2>&1 || true
       else
         echo '  ★ 无 debug.log' >> \$L
       fi
       if [ \"$TWOPASS\" = \"1\" ]; then
         echo '=== ★ 第二遍：验证 SRAM 电池存档【读回】（删 .sav 保留 .srm，隔离 savestate 干扰）===' >> \$L
         ls -l /sdcard/cubegm/saves/\"$ROM_DIR\"/ /sdcard/cubegm/states/\"$ROM_DIR\"/ 2>/dev/null | sed 's/^/  /' >> \$L || true
         # ★ R256 关键隔离：测量对象是 sram 时，.sav 是 zlib savestate（内含 SRAM 快照），
         #   parallel-restore 不重曝 SRAM（实测 size0 恒 0）⇒ 会掩盖 .srm 读回。
         #   删 .sav 只留 .srm，让 core 走干净 retro_load_game（那条路才建立 16384 SRAM）。
         #   只在 CGM_UPGRADE 含 sram 时删；否则（如 1941/cps2 的 .sav 读回）保持原样。
         case \",$CGM_UPGRADE,\" in *,sram,*|*,both,*|*,1,*) rm -f /sdcard/cubegm/saves/\"$ROM_DIR\"/*.sav ;; esac
         rm -f /sdcard/cubegm/debug.log
         ( cd /sdcard/cubegm && timeout 40 \$Q -L /arm-root-device -cpu cortex-a7 -strace \
             -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
             -E LD_LIBRARY_PATH=\"\$LIBP\" \
             -E PATH=/arm-root-device/usr/bin:/usr/bin:/bin \
             -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
             -E CGM_INPUT_HEX=\$INPUT_HEX -E CGM_INPUT_FILL=\$INPUT_FILL \
             -E CGM_KEY2_SEED=\$KEY2_SEED -E CGM_KEY2_HOOK=\$KEY2_SEED -E CGM_KEY2_PROBE=\$KEY2_SEED \
             -E CGM_USB_VID=\$USB_VID -E CGM_USB_PID=\$USB_PID -E CGM_USB_VER=\$USB_VER \
             /sdcard/cubegm/rkgame > /tmp/t13_stdout2.txt 2> /tmp/t13_stderr2.txt )
         echo \"  第二遍 exit=\$?\" >> \$L
         cp -f /sdcard/cubegm/debug.log /tmp/debug.log2 2>/dev/null || true
         cp -f /tmp/t13_stderr2.txt /tmp/t13_stderr2.keep 2>/dev/null || true
         cp -f /tmp/t13_stdout2.txt /tmp/t13_stdout2.keep 2>/dev/null || true
         echo '  --- 第二遍 strace 对 .srm 的访问（读回证据：期望 O_RDONLY）---' >> \$L
         grep -aE 'langrisser2\\.srm' /tmp/t13_stderr2.txt | head -6 | sed 's/^/    /' >> \$L || true
         echo '  --- 第二遍 stdout 的 SRAM 读回 hook ---' >> \$L
         grep -aE 'SRAM load hook|\\[sram\\]' /tmp/t13_stdout2.txt | head -8 | sed 's/^/    /' >> \$L || true
       fi

       echo '=== saves/states ===' >> \$L
       find /sdcard/cubegm/saves /sdcard/cubegm/states -type f 2>/dev/null | sed 's/^/  /' >> \$L || true
       echo REMOTE-DONE >> \$L
        2> "$OUTDIR/_stderr.txt
echo REMOTE-DONE