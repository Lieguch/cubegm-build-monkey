#!/bin/sh
# R558 P0-2b v3: SRAM TWOPASS via virtio-9p shared dir (no console binary dump)
# usage: sh _r558_harness.sh <1|2> <SECS>
#   P1: clean saves -> boot -> A-key -> langrisser2 -> flush .srm 16384B -> copy-out 9p
#   P2: stage share/langrisser2.srm -> boot -> load hook 16384B -> copy-out post-run
# NOTE (measured): guest clock ~0.55-0.6x host; watchdog at guest SECS/2-15 (>=30).
set -e
PASS="${1:-1}"; SECS="${2:-210}"
BURST_AT="${EV3_BURST_AT:-}"; BURST_N="${EV3_BURST_N:-}"
cd /tmp/cgm
echo "R558v3 PASS=$PASS SECS=$SECS $(date -u +%FT%TZ)"

mkdir -p share
mkdir -p rootfs/mnt/sdcard/003 rootfs/mnt/sdcard/cubegm/saves/003
cp -f up/libemu_md.so rootfs/mnt/sdcard/cubegm/cores/libemu_md.so
if [ -f /tmp/cubegm/003.dat ] && [ ! -s rootfs/mnt/sdcard/003/003.dat ]; then
  cp -f /tmp/cubegm/003.dat rootfs/mnt/sdcard/003/003.dat
fi
cp -f up/langrisser2.bin rootfs/mnt/sdcard/003/langrisser2.bin

python3 - <<'PYEOF'
import zipfile, struct, re, os
with zipfile.ZipFile('/tmp/cgm/rootfs/mnt/sdcard/root.dat','w',zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', b'003/langrisser2.bin')
print('ROOTDAT_WROTE', os.path.getsize('/tmp/cgm/rootfs/mnt/sdcard/root.dat'))
s = open('/tmp/cgm/rootfs/mnt/sdcard/cubegm/setting.xml','rb').read()
s2 = re.sub(rb'<autorun[^>]*/>', b'<autorun file="" driver="" />', s, count=1)
open('/tmp/cgm/rootfs/mnt/sdcard/cubegm/setting.xml','wb').write(s2)
p = '/tmp/cgm/rootfs/mnt/sdcard/cubegm/menu.log'
m = bytearray(open(p,'rb').read())
struct.pack_into('<I', m, 0, 0)
struct.pack_into('<I', m, 284, 0)
struct.pack_into('<I', m, 288, 0)
open(p,'wb').write(bytes(m))
print('MENULOG_PATCHED', len(m))
PYEOF

if [ "$PASS" = "2" ]; then
  if [ -s share/langrisser2.srm ]; then
    cp -f share/langrisser2.srm rootfs/mnt/sdcard/cubegm/saves/003/langrisser2.srm
  fi
  echo "STAGED_SRM sha256=$(sha256sum rootfs/mnt/sdcard/cubegm/saves/003/langrisser2.srm 2>/dev/null | cut -c1-16) size=$(stat -c %s rootfs/mnt/sdcard/cubegm/saves/003/langrisser2.srm 2>/dev/null)"
  ls -la rootfs/mnt/sdcard/cubegm/saves/003/
else
  rm -f rootfs/mnt/sdcard/cubegm/saves/003/*
  rm -f share/langrisser2.srm
fi

cat > rootfs/etc/init.d/S00cgmmod <<'EOS'
#!/bin/sh
log() { echo "cmdmod: $*"; }
ld() { if modprobe "$1" 2>&1; then log "modprobe $1 OK"; else log "!!! modprobe $1 FAILED"; fi; }
case "$1" in
 start)
  mount -t devtmpfs devtmpfs /dev 2>&1
  mount -t sysfs sysfs /sys 2>&1
  mount -t proc proc /proc 2>&1
  mkdir -p /dev/dri /dev/snd /dev/input /sdcard/cubegm/saves/003 /mnt/sh
  ld virtio_mmio; ld drm; ld drm_kms_helper; ld drm_shmem_helper; ld virtio_gpu
  ld snd; ld snd_pcm; ld snd_dummy
  ld evdev; ld joydev; ld uinput
  ld 9p; ld 9pnet; ld 9pnet_virtio
  if mount -t 9p -o trans=virtio,version=9p2000.L host0 /mnt/sh 2>&1; then
    log "9p mounted"
    ls /mnt/sh | head -5
  else
    log "!!! 9p mount FAILED"
  fi
  log "--- /dev ---"; ls /dev/dri /dev/input /dev/snd 2>&1
  if [ -x /evdev3_test ]; then
    log "EV3 launch"
    EV3_BURST_AT=__BURSTAT__ EV3_BURST_N=__BURSTN__ /evdev3_test /sdcard/cubegm/controller_db.txt > /dev/console 2>&1 &
  fi
  ( while [ ! -f /sdcard/cubegm/_diag/trace.log ]; do sleep 1; done
    tail -c +0 -f /sdcard/cubegm/_diag/trace.log | grep -aE "tag=[EKk]|[Ss]ram|\.srm|flush|load|slot|fail|root.dat|langrisser" > /dev/console 2>&1 ) &
  ( sleep 30; echo "EV3W TICK 30"; ps | grep -E "rkgame|icube" | grep -v grep ) > /dev/console 2>&1 &
  ( sleep __SRMWAIT__; echo "EV3W SRM_BEGIN"
    if [ -f /sdcard/cubegm/saves/003/langrisser2.srm ]; then
      echo "SRM_SIZE $(wc -c < /sdcard/cubegm/saves/003/langrisser2.srm)"
      cp -f /sdcard/cubegm/saves/003/langrisser2.srm /mnt/sh/langrisser2.srm
      echo "SRM_COPY rc=$? sha=$(sha256sum /mnt/sh/langrisser2.srm 2>/dev/null | cut -c1-16)"
    else
      echo "SRM_ABSENT"
      ls -la /sdcard/cubegm/saves/003/
    fi
    echo "EV3W SRM_END" ) > /dev/console 2>&1 &
  ;;
esac
exit 0
EOS
SRMWAIT=$((SECS / 2 - 15))
[ "$SRMWAIT" -lt 30 ] && SRMWAIT=30
sed -i "s/__SRMWAIT__/$SRMWAIT/" rootfs/etc/init.d/S00cgmmod
sed -i "s/__BURSTAT__/$BURST_AT/" rootfs/etc/init.d/S00cgmmod
sed -i "s/__BURSTN__/$BURST_N/" rootfs/etc/init.d/S00cgmmod
chmod +x rootfs/etc/init.d/S00cgmmod
echo "WATCHDOG_WAIT_GUEST=$SRMWAIT"

cd rootfs && find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -6 > /tmp/cgm/initramfs.cpio.gz
echo "INITRAMFS $(stat -c %s /tmp/cgm/initramfs.cpio.gz) B"

timeout "$SECS" qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2048 -display none -serial stdio -monitor none -no-reboot -net none -global virtio-mmio.force-legacy=false -device virtio-gpu-device -fsdev local,path=/tmp/cgm/share,security_model=none,id=fsdev0 -device virtio-9p-device,fsdev=fsdev0,mount_tag=host0 -kernel /tmp/cgm/vmlinuz -initrd /tmp/cgm/initramfs.cpio.gz -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7" > "/tmp/cgm/boot_r558_p${PASS}.log" 2>&1 || true
echo "QEMU_DONE rc=$?"
ls -la share/
if [ -f share/langrisser2.srm ]; then
  echo "CAPTURED_SRM sha256=$(sha256sum share/langrisser2.srm | cut -c1-16) size=$(stat -c %s share/langrisser2.srm)"
fi