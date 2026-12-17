#!/bin/sh
# ============================================================================
# boot_evdev_qemu.sh —— QEMU 系统态验收：
#     原厂 org 启动链（vendor rootfs.sqsh + S80icube + vendor icube + driver.so）
#   + 复刻侧产物 rkgame（build/rkgame.evdev.elf，内部 evdev 升级层）
#   + 三组随机不同手柄（evdev3_test 用 uinput 按 controller_db 随机抽 3 条注册，
#     其中 pad0 常早于 rkgame 启动，pad1/pad2 在运行中热插）
#
# 判定：tools/evdev3_assert.py 对串口日志逐条核对
#   · 每个 EV3 CREATE 的 (eventN, vid:pid, profile) 都有一条产品自己打的
#     `[evdev] slotN 打开 <eventN> name=... vid:pid=... profile=<同名>`；
#   · 3 个 slot / 3 个 event 互不相同且 btn_n>0；无崩溃标记；
#   · rkgame 在检查点仍存活，QEMU 因超时被 SIGTERM（不是崩溃退出）。
#
# 环境替换（与真机的差异，均在既有方法论内、不修改任何原厂二进制）：
#   · 内核：Alpine armv7 vmlinuz-lts + modloop kmods（原厂 zImage 是 RK3036 专用，QEMU 必挂）
#   · 图形/音频：libdrm.so.2 / libkms.so.1 / libasound.so.2 桩放进 /sdcard/cubegm/lib，
#     S80icube 原厂脚本已 export LD_LIBRARY_PATH=$ICUBE_LD（桩优先于 rootfs 真库）；
#   · guest_shim.so（LD_PRELOAD）只由 rkgame 启动垫片注入（不能全局注入 S80icube：
#     CGM_KEY2_SEED 的绝对地址 0x3E190C 只在 rkgame 的 ET_EXEC 映射内）；
#     shim 的 redirect_dev 对 /dev/input/event* 放行（真实内核对 uinput 设备的 evdev 节点）。
#
# 用法（Linux 主机，需 qemu-system-arm / unsquashfs / cpio / arm-linux-gnueabihf-gcc / ziglang）:
#   sh tools/boot_evdev_qemu.sh
# 环境变量：CGM_BOOTCHAIN_DIR（工作目录，默认 /tmp/cgm）、CGM_SECS（默认 46）、RKGAME_ELF
# 退出码：0 = 三随机手柄全部自动识别 + 存活；非 0 = 失败（看 $V/boot_evdev.log）
# ============================================================================
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
V="${CGM_BOOTCHAIN_DIR:-/tmp/cgm}"
SECS="${CGM_SECS:-46}"
A="$ROOT/bootchain/assets"
NB="https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/armv7/netboot"
RKGAME_ELF="${RKGAME_ELF:-$ROOT/build/rkgame.evdev.elf}"
DB="${CGM_DB:-$ROOT/_sdcard_drop/latest_sram/cubegm/controller_db.txt}"
[ -f "$DB" ] || DB="$ROOT/golden/sdcard_min/controller_db.txt"
SDMIN="$ROOT/golden/sdcard_min"

mkdir -p "$V"
say() { echo "########## $* ##########"; }

say "0) deps"
for c in qemu-system-arm unsquashfs cpio arm-linux-gnueabihf-gcc python3; do
    printf "  %-28s %s\n" "$c" "$(command -v $c 2>/dev/null || echo MISSING)"
done
command -v qemu-system-arm >/dev/null 2>&1 || { echo "need qemu-system-arm"; exit 11; }
command -v arm-linux-gnueabihf-gcc >/dev/null 2>&1 || { echo "need arm-linux-gnueabihf-gcc"; exit 11; }

say "1) kernel (Alpine armv7 lts)"
if [ ! -s "$V/vmlinuz" ]; then
    curl -sfL --max-time 180 -o "$V/vmlinuz" "$NB/vmlinuz-lts" || { echo "download vmlinuz failed"; exit 11; }
fi
echo "  vmlinuz = $(stat -c%s "$V/vmlinuz") B"

say "2) extract vendor rootfs.sqsh"
if [ ! -d "$V/rootfs/bin" ]; then
    rm -rf "$V/rootfs"
    unsquashfs -q -no-xattrs -d "$V/rootfs" "$A/rootfs.sqsh" > "$V/unsq.log" 2>&1
    echo "  rc=$? entries=$(find "$V/rootfs" | wc -l)"
fi
mkdir -p "$V/rootfs/lib/modules"
sh "$ROOT/tools/fetch_kmods.sh" "$V/rootfs/lib/modules" 2>&1 | sed 's/^/  /'

say "3) build instruments (shim / evdev3_test / rkgame wrapper)"
# 3a. guest_shim.so with glibc<=2.29 (must be built by zig targeting 2.29: gcc host libdl gives GLIBC_2.34 refs)
ZIG="${ZIG:-}"
if [ -z "$ZIG" ]; then
    ZIG="$(python3 -c 'import ziglang,os;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null || true)"
fi
[ -x "$ZIG" ] || { echo "need ziglang (pip install ziglang) for shim glibc 2.29 target"; exit 12; }
mkdir -p "$V/shim"
( cd "$ROOT" && CC="$ZIG cc" ZIG_GLOBAL_CACHE_DIR="$V/zigcache_shim" \
    sh tools/build_guest_shim.sh "$V/shim/guest_shim.so" ) 2>&1 | tail -4
if arm-linux-gnueabihf-objdump -T "$V/shim/guest_shim.so" 2>/dev/null | grep -q 'GLIBC_2\.3[4-9]'; then
    echo "  !! shim requires GLIBC_2.34 (device libc is 2.29)"; exit 12
fi

# 3b. evdev3_test (static ARM) + rkgame launcher wrapper (static ARM)
arm-linux-gnueabihf-gcc -O2 -static -o "$V/evdev3_test" "$ROOT/tools/evdev3_test.c" || exit 12
cat > "$V/_rkgame_wrap.c" <<'EOC'
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
int main(int argc, char **argv)
{
    (void)argc;
    setenv("LD_LIBRARY_PATH", "/sdcard/cubegm/lib:/sdcard/cubegm/lib", 1);
    setenv("LD_PRELOAD", "/sdcard/cubegm/lib/guest_shim.so", 1);
    setenv("CGM_KEY2_SEED", "1", 1);
    setenv("CGM_KEY2_HOOK", "1", 1);
    setenv("CGM_SHIM_VERBOSE", "1", 1);
    setenv("CGM_IO_TRACE", "1", 1);
    execv("/sdcard/cubegm/rkgame.real", argv);
    perror("execv rkgame.real");
    return 127;
}
EOC
arm-linux-gnueabihf-gcc -O2 -static -o "$V/rkgame_wrap" "$V/_rkgame_wrap.c" || exit 12

say "4) stage SD (/sdcard/cubegm) + stubs"
SD="$V/rootfs/mnt/sdcard/cubegm"
mkdir -p "$SD/lib" "$SD/cores"
cp -f "$A/sdcard/driver.so" "$A/sdcard/icube" "$SD/" 2>/dev/null
chmod +x "$SD/icube"
# 原厂全量资产里只取启动/菜单必需的小件（cores/*.so 与 003.dat 共 168MB 不参与 evdev 验收）
for f in ui_cn.zip font.ttf joystick.zip setting.xml favorites.lst recent.lst menu.log fileinfo \
         Back_In_The_City.mp3 Button1.wav chord.wav; do
    [ -f "$SDMIN/$f" ] && cp -f "$SDMIN/$f" "$SD/$f"
done
[ -f "$SDMIN/cores/config.xml" ] && cp -f "$SDMIN/cores/config.xml" "$SD/cores/"
[ -f "$SDMIN/cores/filelist.xml" ] && cp -f "$SDMIN/cores/filelist.xml" "$SD/cores/"
cp -f "$DB" "$SD/controller_db.txt"
# 三桩：libdrm/libkms/libasound（与 qemu-user 三桩口径同源）
DRM_STUB="${CGM_DRM_STUB_SO:-$ROOT/report/drmstublib/libdrm.so.2}"
[ -f "$DRM_STUB" ] || DRM_STUB="$ROOT/build/bootchain/lib/libdrm.so.2"
ALSA_STUB="${CGM_ALSA_STUB_SO:-$ROOT/report/alsastublib/libasound.so.2}"
[ -f "$ALSA_STUB" ] || ALSA_STUB="$ROOT/build/bootchain/lib/libasound.so.2"
KMS_STUB="${CGM_KMS_STUB_SO:-$ROOT/build/bootchain/lib/libkms.so.1}"
cp -f "$DRM_STUB" "$SD/lib/libdrm.so.2"
cp -f "$ALSA_STUB" "$SD/lib/libasound.so.2"
cp -f "$KMS_STUB" "$SD/lib/libkms.so.1"
cp -f "$V/shim/guest_shim.so" "$SD/lib/guest_shim.so"
# 复刻产物 + 垫片（S80icube 原厂脚本不动：它已 export LD_LIBRARY_PATH=$ICUBE_LD）
cp -f "$RKGAME_ELF" "$SD/rkgame.real"
cp -f "$V/rkgame_wrap" "$SD/rkgame"
chmod +x "$SD/rkgame" "$SD/rkgame.real" "$SD/lib/guest_shim.so"
ln -sfn /mnt/sdcard "$V/rootfs/sdcard"
cp -f "$V/evdev3_test" "$V/rootfs/evdev3_test"
chmod +x "$V/rootfs/evdev3_test"
echo "  rkgame.real sha256 = $(sha256sum "$SD/rkgame.real" | cut -d' ' -f1)  size=$(stat -c%s "$SD/rkgame.real")"
echo "  shim sha256        = $(sha256sum "$SD/lib/guest_shim.so" | cut -d' ' -f1)  size=$(stat -c%s "$SD/lib/guest_shim.so")"
echo "  libdrm stub sha256 = $(sha256sum "$SD/lib/libdrm.so.2" | cut -d' ' -f1)  size=$(stat -c%s "$SD/lib/libdrm.so.2")"

say "5) init script S00cgmmod (new file; loads real kmods, launches evdev3_test, late ps check)"
cat > "$V/rootfs/etc/init.d/S00cgmmod" <<'EOS'
#!/bin/sh
log() { echo "cmdmod: $*"; }
ld() { if modprobe "$1" 2>&1; then log "modprobe $1 OK"; else log "!!! modprobe $1 FAILED"; fi; }
case "$1" in
 start)
  mount -t devtmpfs devtmpfs /dev 2>&1
  mount -t sysfs sysfs /sys 2>&1
  mount -t proc proc /proc 2>&1
  mkdir -p /dev/dri /dev/snd /dev/input
  ld virtio_mmio; ld drm; ld drm_kms_helper; ld drm_shmem_helper; ld virtio_gpu
  ld snd; ld snd_pcm; ld snd_dummy
  ld evdev; ld joydev; ld uinput
  log "--- /dev ---"; ls /dev/dri /dev/input /dev/snd 2>&1
  if [ -x /evdev3_test ]; then
    log "EV3 launch"
    /evdev3_test /sdcard/cubegm/controller_db.txt > /dev/console 2>&1 &
  fi
  ( sleep 31; echo "EV3W ALIVE_BEGIN"; ps | grep -E "rkgame|icube"; echo "EV3W ALIVE_END" ) > /dev/console 2>&1 &
  ;;
esac
exit 0
EOS
chmod +x "$V/rootfs/etc/init.d/S00cgmmod"

say "6) pack initramfs"
( cd "$V/rootfs" && find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -6 > "$V/initramfs.cpio.gz" )
echo "  initramfs = $(stat -c%s "$V/initramfs.cpio.gz") B"

say "7) boot qemu ${SECS}s"
timeout "$SECS" qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2048 \
  -display none -serial stdio -monitor none -no-reboot -net none \
  -global virtio-mmio.force-legacy=false -device virtio-gpu-device \
  -kernel "$V/vmlinuz" -initrd "$V/initramfs.cpio.gz" \
  -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7" > "$V/boot_evdev.log" 2>&1
echo "  qemu rc=$? (124 = timeout alive)"

say "8) assert"
python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev.log" --require-alive
RC=$?
echo "  log: $V/boot_evdev.log"
exit $RC
