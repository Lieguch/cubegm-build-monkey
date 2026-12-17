#!/bin/sh
# R557 acceptance run: artifact (formal or diag) + rebuilt evdev3_test + live trace tail
# usage: sh _r557_run.sh <elf> <log>
set -e
ELF="$1"; LOG="$2"
cd /tmp/cgm
arm-linux-gnueabihf-gcc -O2 -static -o up/evdev3_test_r557 /sdcard/rk/tools/evdev3_test.c
cp -f up/evdev3_test_r557 rootfs/evdev3_test
chmod +x rootfs/evdev3_test
cp -f "$ELF" rootfs/mnt/sdcard/cubegm/rkgame.real
chmod +x rootfs/mnt/sdcard/cubegm/rkgame.real
sha256sum rootfs/mnt/sdcard/cubegm/rkgame.real
cat > rootfs/etc/init.d/S00cgmmod <<'EOS'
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
  ( while [ ! -f /sdcard/cubegm/_diag/trace.log ]; do sleep 1; done; tail -c +0 -f /sdcard/cubegm/_diag/trace.log > /dev/console 2>&1 ) &
  ( sleep 20; echo "EV3W TICK 20"; ps | grep -E "rkgame|icube" | grep -v grep;
    sleep 12; echo "EV3W TICK 32"; ps | grep -E "rkgame|icube" | grep -v grep;
    sleep 12; echo "EV3W TICK 44"; ps | grep -E "rkgame|icube" | grep -v grep;
    sleep 8; echo "EV3W ALIVE_BEGIN"; ps | grep -E "rkgame|icube" | grep -v grep; echo "EV3W ALIVE_END" ) > /dev/console 2>&1 &
  ;;
esac
exit 0
EOS
chmod +x rootfs/etc/init.d/S00cgmmod
cd rootfs
find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -6 > /tmp/cgm/initramfs.cpio.gz
timeout 62 qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2048 -display none -serial stdio -monitor none -no-reboot -net none -global virtio-mmio.force-legacy=false -device virtio-gpu-device -kernel /tmp/cgm/vmlinuz -initrd /tmp/cgm/initramfs.cpio.gz -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7" > "$LOG" 2>&1 || true
echo qemu_done
ls -la "$LOG"
