#!/bin/sh
# ============================================================================
# pnp_qemu.sh —— evdev 即插即用 / 自适应 **端到端** 测试（复用 bootchain.sh 的真实链路）
#
# ## 为什么单独一个脚本而不是改 bootchain.sh
#   bootchain.sh 的职责是「跑通原厂启动链」，已被 35+ 轮验证、有 7 条固化结论。
#   本脚本**只做增量**：复用它的内核/rootfs/kmods/S00cgmmod，额外注入一个
#   ARM 静态测试程序 `pnp_test`，在 uinput 模块加载后执行。
#   ⇒ 不改 bootchain.sh 一行，避免破坏已验证行为。
#
# ## 关键：这里**没有桩**
#   · 内核 = Alpine vmlinuz-lts（真实 Linux 6.12，非原厂裁剪版）
#   · uinput = Alpine modloop 里**真实的 uinput.ko**，由 S00cgmmod `modprobe` 加载
#   · pnp_test 用 `UI_DEV_CREATE` 让内核真实生成 /dev/input/eventN
#   · 产品代码 `evdev_gamepad.c` 走真实 open/ioctl/read
#   · 断言读的是产品真实状态 `cgm_evdev_state()`
#
# ## 前置
#   · bootchain.sh 已能跑通（首次会下载 vmlinuz/modloop/解 rootfs，约 2-3 分钟）
#   · tools/pnp_e2e_test.c 已用 arm-linux-gnueabihf-gcc 编成静态 ELF
#
# 用法： sh tools/pnp_qemu.sh [秒数]     默认 180 秒
# ============================================================================
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
V="${CGM_BOOTCHAIN_DIR:-/tmp/cgm}"
SECS="${1:-180}"
A="$ROOT/bootchain/assets"
NB="https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/armv7/netboot"

mkdir -p "$V"
echo "########## 0) 依赖 ##########"
for c in qemu-system-arm unsquashfs cpio arm-linux-gnueabihf-gcc nproc; do
    printf "  %-26s %s\n" "$c" "$(command -v $c 2>/dev/null || echo '缺')"
done
if ! command -v qemu-system-arm >/dev/null 2>&1 || ! command -v unsquashfs >/dev/null 2>&1; then
    apt-get update -qq > "$V/apt.log" 2>&1
    DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
        qemu-system-arm squashfs-tools cpio gcc-arm-linux-gnueabihf >> "$V/apt.log" 2>&1
    echo "  apt rc=$?"
fi

echo "########## 1) 通用 ARMv7 内核（真实 Linux，非原厂裁剪版）##########"
# 依据 bootchain.sh 结论【E】：原厂 zImage 是 RK3036 专用，QEMU 上必挂。
if [ ! -s "$V/vmlinuz" ]; then
    curl -sfL --max-time 180 -o "$V/vmlinuz" "$NB/vmlinuz-lts" || { echo "  ★ 内核下载失败"; exit 11; }
fi
echo "  vmlinuz = $(stat -c%s "$V/vmlinuz") B"

echo "########## 2) 解原厂 rootfs ##########"
if [ ! -d "$V/rootfs/bin" ]; then
    rm -rf "$V/rootfs"
    unsquashfs -q -no-xattrs -d "$V/rootfs" "$A/rootfs.sqsh" > "$V/unsq.log" 2>&1
    echo "  rc=$?  条目=$(find "$V/rootfs" 2>/dev/null | wc -l)"
fi

# ★★★ R536 根修：**必须先解 rootfs 再放模块**。
#   事故：原顺序是先 fetch_kmods 到 $V/rootfs/lib/modules，再 `rm -rf $V/rootfs`
#   解 rootfs ⇒ 模块被整个删掉 ⇒ 启动后 `modprobe evdev FAILED`、
#   `/dev/uinput` 不存在、PNP 测试 FATAL 退出。
#   此前没暴露，是因为 rootfs 目录早已存在（`if [ ! -d "$V/rootfs/bin" ]` 跳过解包）。
echo "########## 3) 真实内核模块（含 uinput / joydev / evdev）##########"
sh "$ROOT/tools/fetch_kmods.sh" "$V/rootfs/lib/modules" 2>&1 | sed 's/^/  /'
UINPUT_KO=$(find "$V/rootfs/lib/modules" -name 'uinput.ko*' 2>/dev/null | head -1)
JOYDEV_KO=$(find "$V/rootfs/lib/modules" -name 'joydev.ko*' 2>/dev/null | head -1)
echo "  uinput.ko = ${UINPUT_KO:-★缺失}"
echo "  joydev.ko = ${JOYDEV_KO:-★缺失}"
[ -n "$UINPUT_KO" ] || { echo "  ★ 无 uinput 模块 ⇒ 本测试无法进行（这是真实依赖，不可伪造）"; exit 12; }

echo "########## 4) 编 pnp_test（ARM 静态，连产品代码）##########"
# ★★★ R535：测试必须链接**构成产物的同一份对象** `build/obj/cgm_evdev_gamepad.o`，
#   而不是现场重编 `src/upgrade/evdev_gamepad.c`。
#   差别是实质性的：
#     · 用 .o ⇒ 测的正是被链接进 `rkgame.evdev.elf` 的机器码（同一份 flags/同一份宏）；
#     · 现场重编 ⇒ 只是"源码能过测试"，产物里那份可能因为开关没开而根本没编进去
#       （本轮真实的错：CGM_UPGRADE 默认关，产物里 0 个 evdev 符号，测试却全绿）。
# ★★★ R538（用户要求）：**复刻侧入口链**测试。
#   此前只链 cgm_evdev_gamepad.o（升级层 API），用户指出那"只是原厂 rkgame 的调试结果"。
#   现在改为链**产物里的四份 .o**，只调复刻产物自己的入口 ReadJoystickProc()：
#     FUN_0000c7d8_ReadJoystickProc.o   ← 产物入口（调 ReadUSBJoy(0..3)）
#     cgm_readusbjoy_evdev.o            ← ReadUSBJoy 的 evdev 替换实现
#     cgm_evdev_gamepad.o              ← evdev 主通道
#     factory_local.o                  ← 全局变量（joy_key/joystick_fd/USB_Table…，产物也链它）
#   断言读 joy_key[0..3]（P1 位域，就是 mui_ReadJoystick 读的那个）。
#   ⇒ ReadUSBJoy 的 evdev 分支没编进产物 / 没接上 ⇒ 此处必红。
PNP_MODE="${PNP_MODE:-rebuild}"     # rebuild（默认，复刻侧入口）| api（直调 cgm_evdev_* 旧口径）
EVDEV_OBJ="$ROOT/build/obj/cgm_evdev_gamepad.o"
RJB_OBJ="$ROOT/build/obj/cgm_readusbjoy_evdev.o"
RJP_OBJ="$ROOT/build/obj/FUN_0000c7d8_ReadJoystickProc.o"
FAC_OBJ="$ROOT/build/factory_local.o"
if [ "$PNP_MODE" = "rebuild" ]; then
    for f in "$EVDEV_OBJ" "$RJB_OBJ" "$RJP_OBJ" "$FAC_OBJ"; do
        [ -f "$f" ] || { echo "  ★★ 缺 $f ⇒ 无法做复刻侧入口测试"; exit 14; }
    done
    echo "  ★ 复刻侧入口链对象（全部来自产物 build/obj）:"
    for f in "$EVDEV_OBJ" "$RJB_OBJ" "$RJP_OBJ" "$FAC_OBJ"; do
        echo "    $(stat -c%s "$f" 2>/dev/null) B  $(sha256sum "$f" | cut -d' ' -f1)  $(basename "$f")"
    done
    # 最小闭包 stubs：ReadUSBJoy 的**回退分支**引用的 3 个原厂函数（evdev 主通道不调）。
    # 带计数，断言计数==0（>0 ⇒ 走了回退 ⇒ evdev 没生效 ⇒ 测试报错）。
    arm-linux-gnueabihf-gcc -O1 -static -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard \
        -DPNP_REBUILD_ENTRY -DCGM_ENABLE_EVDEV \
        -I "$ROOT/src/upgrade" -I "$ROOT/src/compat" \
        -Wl,--allow-multiple-definition \
        -o "$V/pnp_test" "$ROOT/tools/pnp_e2e_test.c" "$ROOT/tools/pnp_rebuild_stubs.c" \
        "$RJP_OBJ" "$RJB_OBJ" "$EVDEV_OBJ" "$FAC_OBJ" \
        2> "$V/pnp_cc.log"
else
    if [ -f "$EVDEV_OBJ" ]; then
        echo "  ★ 链接产物同款对象: $EVDEV_OBJ"
        echo "    sha256 = $(sha256sum "$EVDEV_OBJ" | cut -d' ' -f1)"
        LINK_SRC="$EVDEV_OBJ"
    else
        echo "  ★★ 缺 $EVDEV_OBJ ⇒ 回退现场重编（测的不是产物里的那份）"
        LINK_SRC="$ROOT/src/upgrade/evdev_gamepad.c"
    fi
    arm-linux-gnueabihf-gcc -O1 -static -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard \
        -DCGM_ENABLE_EVDEV -I "$ROOT/src/upgrade" -I "$ROOT/src/compat" \
        -o "$V/pnp_test" "$ROOT/tools/pnp_e2e_test.c" "$LINK_SRC" \
        2> "$V/pnp_cc.log"
fi
RC=$?
echo "  rc=$RC  $(stat -c%s "$V/pnp_test" 2>/dev/null || echo 0) B"
if [ "$RC" != "0" ]; then echo "  --- 编译错误 ---"; head -25 "$V/pnp_cc.log" | sed 's/^/    /'; exit 13; fi

echo "########## 5) 铺 SD + S00cgmmod（含 uinput 加载 + 跑 pnp_test）##########"
mkdir -p "$V/rootfs/proc" "$V/rootfs/sys" "$V/rootfs/tmp" "$V/rootfs/run" \
         "$V/rootfs/dev/pts" "$V/rootfs/dev/shm" \
         "$V/rootfs/mnt/sdcard/cubegm/lib"
cp -a "$A/sdcard/." "$V/rootfs/mnt/sdcard/cubegm/" 2>/dev/null
# ★★★ R535 根修（本轮最严重的违背）：**必须把我们的重建产物放进 SD 卡**。
#   事故：此前 `bootchain/assets/sdcard/rkgame` 是**9 月 23 日的原厂二进制**
#   （3,921,108 B / sha 8ff3b4b7），我却在日志里把 "open driver.so sucess"、
#   "open drm!" 当成本方产物的行为汇报 —— 那些全是原厂 rkgame 打的。
#   产物从未进入 QEMU，等于**没测产物**。
#   修法：显式用 `RKGAME_ELF`（默认 build/rkgame.evdev.elf）覆盖 SD 卡上的 rkgame，
#   并在启动前打印它的 sha256 与 evdev 符号数，作为"被测对象身份"的铁证。
RKGAME_ELF="${RKGAME_ELF:-$ROOT/build/rkgame.evdev.elf}"
if [ -f "$RKGAME_ELF" ]; then
    cp -f "$RKGAME_ELF" "$V/rootfs/mnt/sdcard/cubegm/rkgame"
    chmod +x "$V/rootfs/mnt/sdcard/cubegm/rkgame"
    echo "  ★ 被测产物: $RKGAME_ELF"
    echo "    size = $(stat -c%s "$V/rootfs/mnt/sdcard/cubegm/rkgame") B"
    echo "    sha256 = $(sha256sum "$V/rootfs/mnt/sdcard/cubegm/rkgame" | cut -d' ' -f1)"
    echo "    evdev 符号数 = $(arm-linux-gnueabihf-nm "$V/rootfs/mnt/sdcard/cubegm/rkgame" 2>/dev/null | grep -cE 'cgm_evdev_(open|poll|ready|state|devnode|btn_count)')"
else
    echo "  ★★ 警告：$RKGAME_ELF 不存在 ⇒ QEMU 里跑的会是**原厂 rkgame**，本轮结论对产物无效"
fi
# 手柄库（产品要读它做自适应匹配）
cp -f "$ROOT/_sdcard_drop/latest_sram/cubegm/controller_db.txt" \
      "$V/rootfs/mnt/sdcard/cubegm/controller_db.txt" 2>/dev/null
# 补 /sdcard 符号链接：产品代码里路径常量是 /sdcard/cubegm/...
ln -sfn /mnt/sdcard "$V/rootfs/sdcard" 2>/dev/null
chmod +x "$V/rootfs/mnt/sdcard/cubegm/icube" "$V/rootfs/mnt/sdcard/cubegm/rkgame" 2>/dev/null
# 测试程序放 rootfs 根，离线可执行
cp -f "$V/pnp_test" "$V/rootfs/pnp_test"
chmod +x "$V/rootfs/pnp_test"
# ★ R537：加入 DRM 能力探针（取自另一 agent 的 qemu-sim/probe/drm_probe.c）。
#   为什么：driver.so 只打印 "DRM_IOCTL_MODE_CREATE_DUMB failed ret=-1"（ret 不是 errno），
#   把"设备能力不匹配"说成"设备坏"。探针到 API 层把真实 errno 取回来。
if [ -f "$ROOT/tools/drm_probe.c" ]; then
    arm-linux-gnueabihf-gcc -O2 -static -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard \
        -o "$V/drm_probe" "$ROOT/tools/drm_probe.c" 2> "$V/drmprobe_cc.log" || echo "  drm_probe 编译失败"
fi
[ -f "$V/drm_probe" ] && { cp -f "$V/drm_probe" "$V/rootfs/drm_probe"; chmod +x "$V/rootfs/drm_probe"; }
# ★ R543d：joydev 阻塞复现实验（真机 43 号重启根因的 QEMU 复现装置）。
#   独立小程：uinput 造一只"存在但不发事件"的手柄 → open js0 纯 O_RDONLY + read
#   ⇒ exp1 应 BLOCKED / exp2(O_NONBLOCK) 应 EAGAIN。跑完释放设备，不干扰后续 pnp_test。
if [ -f "$ROOT/tools/js_block_test.c" ]; then
    arm-linux-gnueabihf-gcc -O2 -static -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard         -o "$V/js_block_test" "$ROOT/tools/js_block_test.c" 2> "$V/jsblock_cc.log" || echo "  js_block_test 编译失败"
    [ -f "$V/js_block_test" ] && { cp -f "$V/js_block_test" "$V/rootfs/js_block_test"; chmod +x "$V/rootfs/js_block_test"; }
# ★ jsn_test：复现真机 43/45 号 jsN 兜底死点（GetJoystickConfig 返回附近进程消失）。
#   与上面同款对象链接（ReadJoystickProc.o + cgm_readusbjoy_evdev.o + cgm_evdev_gamepad.o + factory_local.o），
#   直接调 ReadJoystickProc() 走产品入口，用 fallback 计数证明是否走到 jsN。
if [ -f "$ROOT/tools/jsn_test.c" ]; then
    arm-linux-gnueabihf-gcc -O1 -static -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard         -DPNP_REBUILD_ENTRY -DCGM_ENABLE_EVDEV         -I "$ROOT/src/upgrade" -I "$ROOT/src/compat"         -Wl,--allow-multiple-definition         -o "$V/jsn_test" "$ROOT/tools/jsn_test.c" "$ROOT/tools/pnp_rebuild_stubs.c"         "$RJP_OBJ" "$RJB_OBJ" "$EVDEV_OBJ" "$FAC_OBJ"         2> "$V/jsn_cc.log" || echo "  jsn_test 编译失败(看 $V/jsn_cc.log)"
    [ -f "$V/jsn_test" ] && { cp -f "$V/jsn_test" "$V/rootfs/jsn_test"; chmod +x "$V/rootfs/jsn_test"; }
fi
# ★ R553：thumb_flag_test —— QEMU 复现 47 号（DisplayThumbnailflag 跨线程 RMW 竞态：
#   主线程按 mui_menu.c:174-177 清 bit0 后等 0 永久卡住；线程用产品同一份 .o）。
if [ -f "$ROOT/tools/thumb_flag_test.c" ] && [ -f "$ROOT/build/obj/FUN_0001972c_mui_DisplayThumbnailThread.o" ]; then
    arm-linux-gnueabihf-gcc -O1 -static -pthread -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard         -o "$V/thumb_flag_test" "$ROOT/tools/thumb_flag_test.c"         "$ROOT/build/obj/FUN_0001972c_mui_DisplayThumbnailThread.o"         2> "$V/thumbflag_cc.log" || echo "  thumb_flag_test 编译失败(看 $V/thumbflag_cc.log)"
    [ -f "$V/thumb_flag_test" ] && { cp -f "$V/thumb_flag_test" "$V/rootfs/thumb_flag_test"; chmod +x "$V/rootfs/thumb_flag_test"; }
fi
fi

cat > "$V/rootfs/etc/init.d/S00cgmmod" <<'EOS'
#!/bin/sh
# ★ 本项目新增（不是原厂文件，红线遵守）。
#   真机上这些驱动由内核 built-in 提供；本沙箱加载**同版本内核的真实模块**。
#
# ★★★ R524 根修：**不得用 `2>/dev/null` 掩盖 modprobe 失败**。
#   事故：R523 版本里 `ld() { modprobe "$1" 2>/dev/null; }` 把错误全吞掉，
#   表现为 `/dev/uinput` 不存在但日志无任何线索 ⇒ 白跑一轮。
#   现在：每次 modprobe 都打到串口；最终校验关键节点是否出现，缺失即打印 dmesg 末段。
log() { echo "cmdmod: $*"; }
ld() {
    if modprobe "$1" 2>&1; then log "modprobe $1 OK"
    else log "!!! modprobe $1 FAILED"; fi
}
need_node() {   # need_node <path> <模块名>
    if [ -e "$1" ]; then log "节点就绪 $1"
    else log "!!! 缺节点 $1（模块 $2）"; dmesg | tail -25; fi
}
case "$1" in
  start)
    # ★★★ R526 根修：**必须先挂 sysfs**。
    #   事故：原脚本只 `mount -t devtmpfs /dev`，没挂 /sys。
    #   pnp_test 拿 UI_GET_SYSNAME 得到 "input19" 后要扫 /sys/class/input/... 才能
    #   把 sysname 映射到 /dev/input/eventN；/sys 为空 ⇒ 映射失败 ⇒ 退到兜底
    #   "取最大 eventN"，而此刻 /dev 下只有 event0（键盘）⇒ 所有手柄都指向 event0
    #   ⇒ 产品 open 了键盘设备 ⇒ 30 台全失败，且失败样子看起来像"产品打不开设备"。
    mount -t devtmpfs devtmpfs /dev 2>&1
    mount -t sysfs    sysfs    /sys 2>&1
    mount -t proc     proc     /proc 2>&1
    mkdir -p /dev/dri /dev/snd /dev/input
    ld virtio_mmio
    ld drm; ld drm_kms_helper; ld drm_shmem_helper; ld virtio_gpu
    ld snd; ld snd_pcm; ld snd_dummy
    ld input_core 2>/dev/null || true
    ld evdev
    ld joydev
    ld uinput
    log "--- /dev/input ---"; ls -l /dev/input 2>&1
    log "--- /dev/uinput ---"; ls -l /dev/uinput 2>&1
    need_node /dev/uinput uinput
    # ★ R537：DRM 能力探针（取 CREATE_DUMB 真实 errno）
    if [ -x /drm_probe ]; then
        log "=== DRM PROBE START ==="
        /drm_probe 2>&1
        log "=== DRM PROBE END ==="
    fi
    # ★ 关键：uinput 就绪后再跑端到端测试
    if [ -x /js_block_test ]; then
        log "=== JSBLOCK START ==="
        /js_block_test /dev/input/js0 exp1 2>&1
        log "=== JSBLOCK exp1 RC=$? (fork-child 自带 6s 判 BLOCKED 并自行回收) ==="
        /js_block_test /dev/input/js0 exp2 2>&1
        log "=== JSBLOCK exp2 RC=$? (0 且有 EAGAIN 行=根修生效) ==="
    fi
    if [ -x /thumb_flag_test ]; then
        log "=== THUMBFLAG START ==="
        /thumb_flag_test 2>&1 | tail -14
        log "=== THUMBFLAG END (HANG 行数即复现次数) ==="
    fi
    if [ -x /jsn_test ]; then
        log "=== JSN START ==="
        /jsn_test 2>&1 & JPID=$!
        ( sleep 25; kill $JPID 2>/dev/null ) &
        wait $JPID; RC=$?
        log "=== JSN RC=$RC (0=存活; 143=25s未退被kill) ==="
    fi
    if [ -x /pnp_test ]; then
        log "=== PNP E2E START ==="
        /pnp_test /sdcard/cubegm/controller_db.txt 3 10 0 @PNP_DUAL@ 2>&1
        log "=== PNP E2E RC=$? ==="
    else
        log "!!! /pnp_test 不存在"
    fi
    ;;
esac
exit 0
EOS
sed -i "s/@PNP_DUAL@/${PNP_DUAL:-0}/" "$V/rootfs/etc/init.d/S00cgmmod"   # R541: dual 场景开关
chmod +x "$V/rootfs/etc/init.d/S00cgmmod"
echo "  /sdcard/cubegm 文件数 = $(find "$V/rootfs/mnt/sdcard/cubegm" -type f 2>/dev/null | wc -l)"

echo "########## 6) initramfs（系统 cpio，newc）##########"
( cd "$V/rootfs" && find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -6 > "$V/initramfs.cpio.gz" )
echo "  initramfs.gz = $(stat -c%s "$V/initramfs.cpio.gz") B"

echo "########## 7) 启动（${SECS}s）##########"
set +e
timeout "$SECS" qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2048 \
  -display none -serial stdio -monitor none -no-reboot -net none \
  -global virtio-mmio.force-legacy=false \
  -device virtio-gpu-device \
  -kernel "$V/vmlinuz" -initrd "$V/initramfs.cpio.gz" \
  -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7" > "$V/pnp_boot.log" 2>&1
echo "  qemu rc=$?（124=超时未退，正常）  行数=$(wc -l < "$V/pnp_boot.log")"

echo "########## 8) 结果判定 ##########"
# ★ R524：原写法 `c=$(grep -acE ... || echo 0)` 在 grep 无匹配时返回 "0\n0"（grep 自己
#   也打一行 0），导致 `[ "$c" -gt 0 ]` 报 "Illegal number"。改为纯 grep -c 并兜底。
hit() {
    c=$(grep -acE "$2" "$V/pnp_boot.log" 2>/dev/null)
    [ -n "$c" ] || c=0
    if [ "$c" -gt 0 ] 2>/dev/null; then printf "  ✓ [%3d] %s\n" "$c" "$1"
    else printf "  · [  0] %s\n" "$1"; fi
}
hit "内核起来"                "Linux version [0-9]"
hit "uinput 设备节点"          "/dev/uinput"
hit "evdev db 载入"            "db 载入 [0-9]+ 条 profile"
hit "evdev slot 打开"          "slot[0-9] 打开 /dev/input/event"
hit "PNP 测试启动"             "PNP E2E START"
hit "PNP 测试结束"             "PNP E2E RC="
hit "全部通过"                 "ALL PASS"
hit "有失败"                   "\*\*\* [0-9]+ FAIL \*\*\*|FATAL"
echo
echo "  --- PNP 测试输出（从 START 到 RC）---"
sed -n '/PNP E2E START/,/PNP E2E RC=/p' "$V/pnp_boot.log" 2>/dev/null | head -80 | sed 's/^/    /'
echo
echo "  --- 末 10 行 ---"
tail -10 "$V/pnp_boot.log" 2>/dev/null | sed 's/^/    /'
echo "########## DONE（完整日志: $V/pnp_boot.log）##########"
