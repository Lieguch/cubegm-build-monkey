#!/bin/sh
# ============================================================================
# upgrade_gate_qemu.sh —— 升级层功能门禁（系统态 QEMU，CI 可跑、自包含）
#
# 覆盖（全部机械判定，退出码 0=全过 / 非0=失败）：
#   evdev 门禁 : 原厂启动链 + 复刻 rkgame 产物 + 3 组随机手柄（uinput 真设备）
#                → tools/evdev3_assert.py --require-alive --require-bits --require-drop
#                （位域断言需要 diag 产物；formal 产物只跑基本项）
#                ★ 含 SYN_DROPPED 用例：EV3_BURST_AT/EV3_BURST_N 驱动 uinput 批量注入
#                  撑爆 evdev client 缓冲 ⇒ 内核 SYN_DROPPED ⇒ 产品 ev_resync
#                  （断言要求 IOEV a=0x0a 在场 且 drop 之后位域仍正确）
#   sram  门禁 : TWOPASS（自制 MD ROM 夹具，无商业 ROM）
#                PASS1 新档 → .srm[0]==0xA5；PASS2 staged 0x5A → .srm[0]==0x5B
#                判据证明「落盘 → 读回 → 再写回」（未读回则停在 0xA5）
#
# 资产来源（全部仓内或公开下载，无真机、无私有归档）：
#   bootchain/assets/rootfs.sqsh, sdcard/{icube,driver.so}  原厂启动链（只读使用，不改）
#   golden/sdcard_min/                                     原厂 SD 资产（cores/软体等）
#   golden/factory.rkgame.bin                              (仅作对照，不参与)
#   Alpine netboot vmlinuz-lts + modloop（tools/fetch_kmods.sh）  内核与真模块
#   tools/build_guest_shim.sh + build_lib{drm,kms,asound}_stub.sh  三桩+shim（与 qemu-user 同源口径）
#   tools/mk_sram_gate_rom.py                              自制 MD ROM（0x1B0 RA 头 → SRAM 16384B）
#
# 用法:  sh tools/upgrade_gate_qemu.sh <evdev|sram|all> [ELF-for-evdev]
#   ELF 默认 build/rkgame.diag（含位域观测），或传 build/rkgame.rebuilt.elf
# 环境:  CGM_GATE_DIR（工作目录，默认 /tmp/cgm_gate）；CGM_GATE_SECS（单趟 QEMU 秒，默认 46/200）
#        CGM_GATE_MAIN_ROUNDS（主趟随机手柄抽取轮数，默认 1；每轮不同种子独立断言）
# 红线:  不改原厂任何文件；本脚本只读复用 bootchain/assets 与 golden/。
# ============================================================================
set -u
MODE="${1:-evdev}"
ELF="${2:-}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
V="${CGM_GATE_DIR:-/tmp/cgm_gate}"
A="$ROOT/bootchain/assets"
SDMIN="$ROOT/golden/sdcard_min"
# 默认被测产物：优先 build/rkgame.diag（含 IOEV 位域观测），否则投放包里的 diag
if [ -z "$ELF" ]; then
    for c in "$ROOT/build/rkgame.diag" "$ROOT/_sdcard_drop/latest_sram/cubegm/rkgame.diag"; do
        if [ -s "$c" ]; then ELF="$c"; break; fi
    done
fi
NB="https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/armv7/netboot"

say() { echo "#### $*"; }

# ---------- 0) 依赖 ----------
say "0) deps"
for c in qemu-system-arm unsquashfs cpio arm-linux-gnueabihf-gcc python3; do
    printf "  %-26s %s\n" "$c" "$(command -v $c 2>/dev/null || echo MISSING)"
done
command -v qemu-system-arm >/dev/null 2>&1 || { echo "need qemu-system-arm"; exit 11; }
command -v unsquashfs >/dev/null 2>&1 || { echo "need squashfs-tools"; exit 11; }
command -v arm-linux-gnueabihf-gcc >/dev/null 2>&1 || { echo "need arm-linux-gnueabihf-gcc"; exit 11; }
ZIG="${ZIG:-}"
if [ -z "$ZIG" ]; then
    ZIG="$(python3 -c 'import ziglang,os;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null || true)"
fi
[ -x "$ZIG" ] || { echo "need zig (pip install ziglang) for shim/stub build (glibc 2.29 target)"; exit 12; }

# ---------- 1) 内核 + 真模块 + 原厂 rootfs ----------
mkdir -p "$V"
say "1) kernel / modules / vendor rootfs"
# vmlinuz + kmod 闭包随仓入库（bootchain/assets/vmlinuz_lts 与 kmods_lts.tar.gz）：
#   CI（ubuntu-22.04）的 squashfs-tools 4.5 解不了 Alpine modloop（xz + arm/armthumb BCJ）
#   ⇒ guest 无 uinput/drm/9p ⇒ EV3 CREATE=0（R561 CI 首跑实测）。
#   预打包 20 个 .ko 的依赖闭包（1.1MB）+ 同版本 vmlinuz 入库 ⇒ 门禁不再依赖
#   CI 镜像的 unsquashfs 版本，也不再依赖在线 modloop。
if [ -s "$ROOT/bootchain/assets/vmlinuz_lts" ]; then
    cp -f "$ROOT/bootchain/assets/vmlinuz_lts" "$V/vmlinuz"
elif [ ! -s "$V/vmlinuz" ]; then
    curl -sfL --max-time 180 -o "$V/vmlinuz" "$NB/vmlinuz-lts" || { echo "download vmlinuz failed"; exit 11; }
fi
echo "  vmlinuz = $(stat -c %s "$V/vmlinuz") B"
if [ ! -d "$V/rootfs/bin" ]; then
    rm -rf "$V/rootfs"
    unsquashfs -q -no-xattrs -d "$V/rootfs" "$A/rootfs.sqsh" > "$V/unsq.log" 2>&1
    echo "  rootfs rc=$? entries=$(find "$V/rootfs" | wc -l)"
fi
mkdir -p "$V/rootfs/lib/modules"
if [ -f "$ROOT/bootchain/assets/kmods_lts.tar.gz" ]; then
    KM="$ROOT/bootchain/assets/kmods_lts.tar.gz"
    KV="$(tar tzf "$KM" | grep -m1 -oE '[0-9]+\.[0-9]+\.[0-9]+-[0-9]+-lts' || true)"
    [ -n "$KV" ] || KV="6.12.115-0-lts"
    mkdir -p "$V/rootfs/lib/modules/$KV"
    tar xzf "$KM" -C "$V/rootfs/lib/modules/$KV" || { echo "  !! kmods_lts.tar.gz extract failed"; exit 12; }
    echo "  kmods bundled: $(find "$V/rootfs/lib/modules/$KV" -name '*.ko' | wc -l) .ko under $KV"
else
    sh "$ROOT/tools/fetch_kmods.sh" "$V/rootfs/lib/modules" 2>&1 | sed 's/^/  /'
fi

# ---------- 2) 三桩 + shim + 装置 ----------
say "2) instruments (shim / stubs / evdev3_test / wrap)"
mkdir -p "$V/shim" "$V/lib"
( cd "$ROOT" && CC="$ZIG cc" ZIG_GLOBAL_CACHE_DIR="$V/zigcache" \
    sh tools/build_guest_shim.sh "$V/shim/guest_shim.so" ) 2>&1 | tail -3
[ -s "$V/shim/guest_shim.so" ] || { echo "shim build failed"; exit 12; }
if arm-linux-gnueabihf-objdump -T "$V/shim/guest_shim.so" 2>/dev/null | grep -q 'GLIBC_2\.3[4-9]'; then
    echo "  !! shim requires GLIBC_2.34 (device libc is 2.29)"; exit 12
fi
CC="$ZIG cc" sh "$ROOT/tools/build_libdrm_stub.sh"    "$V/lib" >/dev/null 2>&1 || true
CC="$ZIG cc" sh "$ROOT/tools/build_libkms_stub.sh"    "$V/lib" >/dev/null 2>&1 || true
CC="$ZIG cc" sh "$ROOT/tools/build_libasound_stub.sh" "$V/lib" >/dev/null 2>&1 || true
for f in libdrm.so.2 libkms.so.1 libasound.so.2; do
    [ -s "$V/lib/$f" ] || { echo "  !! stub missing: $f"; exit 12; }
done
arm-linux-gnueabihf-gcc -O2 -static -o "$V/evdev3_test" "$ROOT/tools/evdev3_test.c" || exit 12

cat > "$V/_wrap.c" <<'EOC'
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
arm-linux-gnueabihf-gcc -O2 -static -o "$V/rkgame_wrap" "$V/_wrap.c" || exit 12

# ---------- 3) 铺 SD 环境 ----------
say "3) stage SD"
SD="$V/rootfs/mnt/sdcard/cubegm"
mkdir -p "$SD/lib" "$SD/cores" "$V/rootfs/mnt/sdcard/003" "$SD/saves/003"
# driver.so 与 golden/sdcard_min/driver.so 同 sha（16bbf93d…）⇒ bootchain 里没有就用 golden 的
if [ -f "$A/sdcard/driver.so" ]; then cp -f "$A/sdcard/driver.so" "$SD/"; else cp -f "$SDMIN/driver.so" "$SD/"; fi
[ -f "$A/sdcard/icube" ] && cp -f "$A/sdcard/icube" "$SD/"
chmod +x "$SD/icube" 2>/dev/null || true
[ -s "$SD/driver.so" ] || { echo "  !! driver.so missing"; exit 12; }
[ -s "$SD/icube" ] || { echo "  !! icube missing"; exit 12; }
for f in ui_cn.zip font.ttf joystick.zip setting.xml favorites.lst recent.lst menu.log fileinfo \
         Back_In_The_City.mp3 Button1.wav chord.wav; do
    [ -f "$SDMIN/$f" ] && cp -f "$SDMIN/$f" "$SD/$f"
done
cp -f "$SDMIN/cores/config.xml" "$SDMIN/cores/filelist.xml" "$SD/cores/" 2>/dev/null || true
cp -f "$SDMIN/cores/libemu_md.so" "$SD/cores/" 2>/dev/null || true
cp -f "$SDMIN/controller_db.txt" "$SD/controller_db.txt"
[ -f "$SDMIN/003.dat" ] && cp -f "$SDMIN/003.dat" "$V/rootfs/mnt/sdcard/003/003.dat"
cp -f "$V/lib/libdrm.so.2" "$V/lib/libkms.so.1" "$V/lib/libasound.so.2" "$SD/lib/"
cp -f "$V/shim/guest_shim.so" "$SD/lib/guest_shim.so"
ln -sfn /mnt/sdcard "$V/rootfs/sdcard"
cp -f "$V/evdev3_test" "$V/rootfs/evdev3_test"; chmod +x "$V/rootfs/evdev3_test"
cp -f "$V/rkgame_wrap" "$SD/rkgame"; chmod +x "$SD/rkgame"
echo "  SD staged: $(ls "$SD" | wc -l) entries"

# ---------- 4) root.dat 夹具 + setting/menu.log 归零（R459/R558 同款）----------
say "4) fixtures (root.dat zip / setting.xml / menu.log)"
python3 - "$V" <<'PYEOF'
import zipfile, struct, re, sys
V = sys.argv[1]
with zipfile.ZipFile(V + '/rootfs/mnt/sdcard/root.dat', 'w', zipfile.ZIP_DEFLATED) as z:
    z.writestr('fileinfo.txt', b'003/langrisser2.bin')
s = open(V + '/rootfs/mnt/sdcard/cubegm/setting.xml', 'rb').read()
s2 = re.sub(rb'<autorun[^>]*/>', b'<autorun file="" driver="" />', s, count=1)
open(V + '/rootfs/mnt/sdcard/cubegm/setting.xml', 'wb').write(s2)
p = V + '/rootfs/mnt/sdcard/cubegm/menu.log'
m = bytearray(open(p, 'rb').read())
struct.pack_into('<I', m, 0, 0)
struct.pack_into('<I', m, 284, 0)
struct.pack_into('<I', m, 288, 0)
open(p, 'wb').write(bytes(m))
print('FIXTURES_OK')
PYEOF

write_init() {  # $1=burst_at $2=burst_n $3=srmwait $4=ev3mode $5=seed（可空）
cat > "$V/rootfs/etc/init.d/S00cgmmod" <<EOS
#!/bin/sh
log() { echo "cmdmod: \$*"; }
ld() { if modprobe "\$1" 2>&1; then log "modprobe \$1 OK"; else log "!!! modprobe \$1 FAILED"; fi; }
case "\$1" in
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
  else
    log "!!! 9p mount FAILED"
  fi
  log "--- /dev ---"; ls /dev/dri /dev/input /dev/snd 2>&1
  if [ -x /evdev3_test ]; then
    log "EV3 launch"
    EV3_MODE=${4:-} EV3_SEED=${5:-} EV3_BURST_AT=${1:-} EV3_BURST_N=${2:-} /evdev3_test /sdcard/cubegm/controller_db.txt > /dev/console 2>&1 &
  fi
  ( while [ ! -f /sdcard/cubegm/_diag/trace.log ]; do sleep 1; done
    tail -c +0 -f /sdcard/cubegm/_diag/trace.log | grep -aE "tag=[EKk]|[Ss]ram|\.srm|flush|load|slot|fail|root.dat|langrisser" > /dev/console 2>&1 ) &
  ( sleep 30; echo "EV3W TICK 30"; ps | grep -E "rkgame|icube" | grep -v grep ) > /dev/console 2>&1 &
  ( sleep $3; echo "EV3W SRM_BEGIN"
    if [ -f /sdcard/cubegm/saves/003/langrisser2.srm ]; then
      echo "SRM_SIZE \$(wc -c < /sdcard/cubegm/saves/003/langrisser2.srm)"
      cp -f /sdcard/cubegm/saves/003/langrisser2.srm /mnt/sh/langrisser2.srm
      echo "SRM_COPY rc=\$? sha=\$(sha256sum /mnt/sh/langrisser2.srm 2>/dev/null | cut -c1-16)"
    else
      echo "SRM_ABSENT"
    fi
    echo "EV3W SRM_END" ) > /dev/console 2>&1 &
  ;;
esac
exit 0
EOS
chmod +x "$V/rootfs/etc/init.d/S00cgmmod"
}

run_qemu() {  # $1=secs $2=logfile
    ( cd "$V/rootfs" && find . -print0 | cpio --null -o -H newc --quiet 2>/dev/null | gzip -6 > "$V/initramfs.cpio.gz" )
    timeout "$1" qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2048 -display none -serial stdio \
        -monitor none -no-reboot -net none -global virtio-mmio.force-legacy=false -device virtio-gpu-device \
        -fsdev local,path="$V/share",security_model=none,id=fsdev0 \
        -device virtio-9p-device,fsdev=fsdev0,mount_tag=host0 \
        -kernel "$V/vmlinuz" -initrd "$V/initramfs.cpio.gz" \
        -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7" > "$2" 2>&1
    echo "  qemu rc=$? (124 = timeout/alive)"
}

# ============================ R589 sweep426 ============================
if [ "$MODE" = "sweep426" ]; then
    say "7) sweep426 (426 条 profile 逐条 插拔 + 按键映射)"
    cp -f "$ELF" "$SD/rkgame.real" || { echo "  !! ELF missing: $ELF"; exit 13; }
    chmod +x "$SD/rkgame.real"
    cp -f "$ROOT/build/sweep426.txt" "$SD/sweep426.txt" || { echo "  !! sweep426.txt missing"; exit 13; }
    arm-linux-gnueabihf-gcc -O2 -static -o "$V/evdev3_test" "$ROOT/tools/evdev3_test.c" || exit 12
    cp -f "$V/evdev3_test" "$V/rootfs/evdev3_test"; chmod +x "$V/rootfs/evdev3_test"
    S_START="${CGM_SWEEP_START:-0}"
    S_END="${CGM_SWEEP_END:-425}"
    S_SECS="${CGM_SWEEP_SECS:-420}"
    S_TAG="${CGM_SWEEP_TAG:-sweep}"
    S_LOG="$V/boot_evdev_${S_TAG}.log"
    rm -rf "$V/share"; mkdir -p "$V/share"
    cat > "$V/rootfs/etc/init.d/S00cgmmod" <<EOS
#!/bin/sh
log() { echo "cmdmod: \$*"; }
ld() { if modprobe "\$1" 2>&1; then log "modprobe \$1 OK"; else log "!!! modprobe \$1 FAILED"; fi; }
case "\$1" in
 start)
  mount -t devtmpfs devtmpfs /dev 2>&1
  mount -t sysfs sysfs /sys 2>&1
  mount -t proc proc /proc 2>&1
  mkdir -p /dev/dri /dev/snd /dev/input /sdcard/cubegm/saves/003 /mnt/sh
  ld virtio_mmio; ld drm; ld drm_kms_helper; ld drm_shmem_helper; ld virtio_gpu
  ld snd; ld snd_pcm; ld snd_dummy
  ld evdev; ld joydev; ld uinput
  ld 9p; ld 9pnet; ld 9pnet_virtio
  mount -t 9p -o trans=virtio,version=9p2000.L host0 /mnt/sh 2>&1 || log "!!! 9p mount FAILED"
  if [ -x /evdev3_test ]; then
    log "EV3 sweep launch ${S_START}..${S_END}"
    EV3_MODE=sweep EV3_SWEEP_FILE=/sdcard/cubegm/sweep426.txt EV3_SWEEP_START=${S_START} EV3_SWEEP_END=${S_END} \\
      EV3_SWEEP_OPEN_MS=${CGM_SWEEP_OPEN_MS:-450} EV3_SWEEP_HOLD_MS=${CGM_SWEEP_HOLD_MS:-150} \\
      EV3_SWEEP_REL_MS=${CGM_SWEEP_REL_MS:-100} EV3_SWEEP_UNPLUG_MS=${CGM_SWEEP_UNPLUG_MS:-450} \\
      EV3_SWEEP_REINSERT=${CGM_SWEEP_REINSERT:-1} /evdev3_test /sdcard/cubegm/controller_db.txt > /dev/console 2>&1 &
  fi
  ( while [ ! -f /sdcard/cubegm/_diag/trace.log ]; do sleep 1; done
    tail -c +0 -f /sdcard/cubegm/_diag/trace.log | grep -aE "tag=[EKk]|slot|移除" > /dev/console 2>&1 ) &
  ;;
esac
exit 0
EOS
    chmod +x "$V/rootfs/etc/init.d/S00cgmmod"
    run_qemu "$S_SECS" "$S_LOG"
    if [ -f "$V/share/trace_sweep.log" ]; then
        cp -f "$V/share/trace_sweep.log" "$V/trace_${S_TAG}.log"
        echo "  sweep trace: $V/trace_${S_TAG}.log ($(stat -c %s "$V/trace_${S_TAG}.log" 2>/dev/null || echo 0) B)"
    else
        echo "  sweep trace: MISSING ($V/share/trace_sweep.log)"
    fi
    echo "  sweep log: $S_LOG"
    exit 0
fi

# ============================ evdev 门禁 ============================
if [ "$MODE" = "evdev" ] || [ "$MODE" = "all" ]; then
    say "5) evdev gate (3 random pads + bit-field)"
    cp -f "$ELF" "$SD/rkgame.real" 2>/dev/null || true
    [ -s "$SD/rkgame.real" ] || { echo "  !! ELF not found: $ELF"; exit 13; }
    chmod +x "$SD/rkgame.real"
    echo "  rkgame.real sha256=$(sha256sum "$SD/rkgame.real" | cut -d' ' -f1 | cut -c1-16)"
    rm -rf "$V/share"; mkdir -p "$V/share"
    # ★ R563（P2-2b）：SYN_DROPPED 用例纳入 evdev 门禁。
    #   EV3_BURST_AT 现为 **round 序号**（evdev3_test 在注入循环第 N 轮开始前触发；
    #   旧版是"sleep 秒数"，会阻塞 PRESS 注入 —— box 自测 75s 只出 12 个 PRESS）。
    #   pump_burst() 一次 write(4096 事件) 批量灌 → uinput_write 内核循环整段注入
    #   → 手柄 evdev client 缓冲(64~256)写满 → 内核打 SYN_DROPPED → 产品 ev_resync()
    #   打 IOEV tag=E a=0x0a。断言 --require-drop：DROPPED 在场 + burst 已执行
    #   + drop 之后仍有 EV3 PRESS 与非零 K/k（重同步后位域仍正确）。
    BROUND="${CGM_GATE_BURST_ROUND:-1}"
    BN="${CGM_GATE_BURST_N:-4096}"
    # ★ R588：随机手柄抽取轮数扩到 CGM_GATE_MAIN_ROUNDS（默认 1）。每轮用不同种子
    #   从 426 条官方 profile 中随机抽 3 个手柄做全位域断言 ⇒ 扩大"任意第三方手柄
    #   识别路径"的机械覆盖面（真机只有两块手柄，无法广泛实测，用官方库做多轮抽样）。
    MR="${CGM_GATE_MAIN_ROUNDS:-1}"
    EVRC=0
    rr=1
    while [ "$rr" -le "$MR" ]; do
        SEED=$((20260000 + rr * 7919))
        LOGF="$V/boot_evdev_r${rr}.log"
        say "5.r$rr) evdev gate random pads (seed=$SEED)"
        rm -rf "$V/share"; mkdir -p "$V/share"
        write_init "$BROUND" "$BN" 60 "" "$SEED"
        run_qemu "${CGM_GATE_SECS_EVDEV:-60}" "$LOGF"
        # diag 产物才有 IOEV K/k 位域 → 自动判定；formal 产物只判基本项
        if grep -aq "### build=" "$LOGF" 2>/dev/null || grep -aq "IOEV tag=K" "$LOGF" 2>/dev/null; then
            python3 "$ROOT/tools/evdev3_assert.py" "$LOGF" --require-alive --require-bits --require-drop
        else
            # formal 产物无 IOEV 探针 ⇒ --require-drop 无从判定（探针 diag-only）：
            # 只判基本项。要跑 drop 门禁必须传 diag 产物（build-diag 的 rkgame.diag）。
            python3 "$ROOT/tools/evdev3_assert.py" "$LOGF" --require-alive
        fi
        RC=$?
        echo "  evdev gate r$rr rc=$RC"
        if [ "$EVRC" -eq 0 ] && [ "$RC" -ne 0 ]; then EVRC=$RC; fi
        rr=$((rr + 1))
    done
    echo "  evdev gate rc=$EVRC"

    # ★ R571（52号症状 QEMU 复现）：1拖1 + 多候选 vid:pid(20bc:5500) + 设备名对不上。
    #   旧 R569 语义 match_prof 返回 NULL ⇒ 兜底映射(只认 BTN_SOUTH 等标准键名)
    #   ⇒ 索引注册键全丢 = 52号「A/B 全程缺席 / 按键错位 / 1拖1 无反应」。
    #   R570 修复后必须: slot0 打开、profile=表序第一条（非兜底）、A/B 位 0->1->0。
    #   CGM_GATE_AMBIG_SECS 可用环境变量覆盖秒数（调试用）。
    if [ "${CGM_GATE_AMBIG:-1}" = "1" ]; then
        say "5b) evdev gate ambig (52号: 1拖1 + 20bc:5500 多候选 + 名称对不上)"
        rm -rf "$V/share"; mkdir -p "$V/share"
        write_init "" "" 999 "ambig1"
        run_qemu "${CGM_GATE_AMBIG_SECS:-45}" "$V/boot_evdev_ambig.log"
        # 正式版不含 IOEV tag=K 探针 ⇒ 不跑依赖探针的位域断言（同主趟 --require-alive 口径）
        if grep -aq "IOEV tag=K" "$V/boot_evdev_ambig.log" 2>/dev/null; then
            python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev_ambig.log" --ambig
        else
            python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev_ambig.log" --ambig --no-probe
        fi
        AMBRC=$?
        echo "  evdev ambig gate rc=$AMBRC"
        if [ "$EVRC" -eq 0 ] && [ "$AMBRC" -ne 0 ]; then EVRC=$AMBRC; fi
    fi
    # ★ R573（53 号真机「P1 完全无反应」根因回归）：非手柄不抢占 slot0。
    #   装置先建 1 个键盘节点（非手柄），再建 1 个手柄。断言：键盘被 NOT_PAD 标记、
    #   产品只开 1 个 slot 且是手柄落 slot0、位域 0->1->0。
    if [ "${CGM_GATE_NONPAD:-1}" = "1" ]; then
        say "5c) evdev gate nonpad (53号: 键盘节点不抢占 slot0)"
        rm -rf "$V/share"; mkdir -p "$V/share"
        write_init "" "" 999 "nonpad"
        run_qemu "${CGM_GATE_NONPAD_SECS:-45}" "$V/boot_evdev_nonpad.log"
        if grep -aq "IOEV tag=K" "$V/boot_evdev_nonpad.log" 2>/dev/null; then
            python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev_nonpad.log" --nonpad
        else
            python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev_nonpad.log" --nonpad --no-probe
        fi
        NPCRC=$?
        echo "  evdev nonpad gate rc=$NPCRC"
        if [ "$EVRC" -eq 0 ] && [ "$NPCRC" -ne 0 ]; then EVRC=$NPCRC; fi
    fi
    # ★ R587（62号 1拖2 L1/L2、R1/R2 对调）：0810:0001 ver=0x0110 必须命中原厂 joystick.zip
    # 内建标定表（TL1=序号4/0x124、TL2=序号6/0x126），而非官方 profile 366 的对调肩键序号。
    if [ "${CGM_GATE_JOYZIP:-1}" = "1" ]; then
        say "5d) evdev gate joyzip (62号: 0810:0001 原厂标定表优先 + 肩键不互换)"
        rm -rf "$V/share"; mkdir -p "$V/share"
        write_init "" "" 999 "joyzip"
        run_qemu "${CGM_GATE_JOYZIP_SECS:-45}" "$V/boot_evdev_joyzip.log"
        if grep -aq "IOEV tag=K" "$V/boot_evdev_joyzip.log" 2>/dev/null; then
            python3 "$ROOT/tools/evdev3_assert.py" "$V/boot_evdev_joyzip.log" --joyzip
        else
            # formal 产物无 tag=K 探针：校验原厂标定已生效（slot0 命中 0810:0001，use_fcfg 走原厂表）
            if grep -aE "\[evdev\] slot0 打开 .*vid:pid=0810:0001 .*profile=\(兜底映射\)" "$V/boot_evdev_joyzip.log" >/dev/null; then
                echo "PASS joyzip formal: slot0 0810:0001 命中原厂标定表（profile=(兜底映射) 非 Twin USB profile 366）"
            else
                echo "FAIL joyzip formal: slot0 0810:0001 未命中原厂标定表"
                false
            fi
        fi
        JZRC=$?
        echo "  evdev joyzip gate rc=$JZRC"
        if [ "$EVRC" -eq 0 ] && [ "$JZRC" -ne 0 ]; then EVRC=$JZRC; fi
    fi
    echo "  evdev gate rc=$EVRC"
    [ "$MODE" = "evdev" ] && exit $EVRC
    # ★ R561e：all 模式必须把 evdev 的失败带进最终退出码。
    #   旧写法只有上面一行 ⇒ evdev rc=1 而 SRAM 通过时 job rc=0（**假绿**；
    #   R561 CI 第二轮实测：evdev bit-field 14/18 FAIL 但 job success）。
    ALLRC=${EVRC:-0}
fi

# ============================ sram 门禁 ============================
if [ "$MODE" = "sram" ] || [ "$MODE" = "all" ]; then
    say "6) sram gate (TWOPASS with self-made MD ROM)"
    python3 "$ROOT/tools/mk_sram_gate_rom.py" "$V/sramgate.bin" | tail -1
    cp -f "$V/sramgate.bin" "$V/rootfs/mnt/sdcard/003/langrisser2.bin"
    [ -n "$ELF" ] && cp -f "$ELF" "$SD/rkgame.real" 2>/dev/null || true
    [ -s "$SD/rkgame.real" ] || { echo "  !! ELF not found: $ELF"; exit 13; }
    chmod +x "$SD/rkgame.real"
    rm -rf "$V/share"; mkdir -p "$V/share"
    SECS="${CGM_GATE_SECS_SRAM:-200}"

    # ---- PASS1: 新档 → 期望 .srm[0] == 0xA5 ----
    rm -f "$SD/saves/003/"* "$V/share/langrisser2.srm" 2>/dev/null
    write_init "" "" "$((SECS / 2 - 15))" ""
    run_qemu "$SECS" "$V/boot_sram_p1.log"
    if [ -f "$V/share/langrisser2.srm" ]; then
        B1="$(python3 -c "import sys;d=open(sys.argv[1],'rb').read();print('%02x'%d[0] if d else 'none')" "$V/share/langrisser2.srm")"
        S1="$(stat -c %s "$V/share/langrisser2.srm")"
    else
        B1="none"; S1=0
    fi
    echo "  PASS1: size=$S1 byte0=$B1  (want 16384 / a5)"
    FL1="$(grep -ac 'flush SAVE_RAM' "$V/boot_sram_p1.log" 2>/dev/null || true)"
    CR1="$(grep -ac '真崩溃\|Segmentation\|double free' "$V/boot_sram_p1.log" 2>/dev/null || true)"
    echo "  PASS1: flush_lines=$FL1 crash_markers=$CR1"

    # ---- PASS2: staged 0x5A → 期望 .srm[0] == 0x5B（读回后才可能）----
    python3 - "$V/share/langrisser2.srm" <<'PYEOF'
import sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
d[0] = 0x5A
open(p, 'wb').write(d)
print('STAGED_TO_5A len=%d' % len(d))
PYEOF
    # 把 staged .srm 放进 guest 的 saves 目录（load 才会读到 0x5A）
    cp -f "$V/share/langrisser2.srm" "$SD/saves/003/langrisser2.srm"
    echo "  STAGED_IN_GUEST sha256=$(sha256sum "$SD/saves/003/langrisser2.srm" | cut -c1-16)"
    write_init "" "" "$((SECS / 2 - 15))" ""
    run_qemu "$SECS" "$V/boot_sram_p2.log"
    if [ -f "$V/share/langrisser2.srm" ]; then
        B2="$(python3 -c "import sys;d=open(sys.argv[1],'rb').read();print('%02x'%d[0] if d else 'none')" "$V/share/langrisser2.srm")"
        S2="$(stat -c %s "$V/share/langrisser2.srm")"
    else
        B2="none"; S2=0
    fi
    echo "  PASS2: size=$S2 byte0=$B2  (want 16384 / 5b)"
    LD2="$(grep -ac 'load SAVE_RAM' "$V/boot_sram_p2.log" 2>/dev/null || true)"
    FL2="$(grep -ac 'flush SAVE_RAM' "$V/boot_sram_p2.log" 2>/dev/null || true)"
    CR2="$(grep -ac '真崩溃\|Segmentation\|double free' "$V/boot_sram_p2.log" 2>/dev/null || true)"
    echo "  PASS2: load_lines=$LD2 flush_lines=$FL2 crash_markers=$CR2"

    FAILS=0
    [ "$S1" = "16384" ] && [ "$B1" = "a5" ] || { echo "  FAIL: PASS1 want 16384/a5 got $S1/$B1"; FAILS=$((FAILS+1)); }
    [ "$S2" = "16384" ] && [ "$B2" = "5b" ] || { echo "  FAIL: PASS2 want 16384/5b got $S2/$B2"; FAILS=$((FAILS+1)); }
    [ "$FL1" -ge 1 ] || { echo "  FAIL: PASS1 no flush SAVE_RAM line"; FAILS=$((FAILS+1)); }
    [ "$LD2" -ge 1 ] || { echo "  FAIL: PASS2 no load SAVE_RAM line"; FAILS=$((FAILS+1)); }
    [ "$CR1" -eq 0 ] || { echo "  FAIL: PASS1 crash markers=$CR1"; FAILS=$((FAILS+1)); }
    [ "$CR2" -eq 0 ] || { echo "  FAIL: PASS2 crash markers=$CR2"; FAILS=$((FAILS+1)); }
    if [ "$FAILS" -eq 0 ]; then echo "  SRAM GATE PASS"; else echo "  SRAM GATE FAIL ($FAILS)"; fi
    echo "  logs: $V/boot_sram_p1.log $V/boot_sram_p2.log"
    SRRC=$([ "$FAILS" -eq 0 ] && echo 0 || echo 1)
    if [ "${ALLRC:-0}" -ne 0 ] || [ "$SRRC" -ne 0 ]; then
        echo "  GATE FAIL (evdev rc=${ALLRC:-0} sram rc=$SRRC)"
        exit 1
    fi
    echo "  GATE PASS (evdev + sram)"
    exit 0
fi
