#!/bin/bash
# ============================================================
# mk_initramfs.sh —— 为 QEMU vexpress 构建最小 initramfs（真实内核启动用）
#
# 内容：
#   /init          —— busybox sh 脚本，挂载 /proc /sys /dev，跑 /pnp_test
#   /bin/busybox   —— ARM EABI5 静态（宿主已有，直接拷贝）
#   /pnp_test      —— 端到端即插即用测试（真实 uinput）
#   /controller_db.txt —— 从仓库拷入
#
# ★ 为什么用 initramfs 而不是 rootfs 镜像：
#   本轮只需验证 evdev/uinput 语义，不需要完整用户态。initramfs 由内核
#   直接解压到 tmpfs，device 节点由 devtmpfs 提供，最贴近真实 evdev 路径。
# ============================================================
set -e

OUT=${1:-/data/workspace/initramfs.cpio.gz}
SRC=${2:-/data/workspace/kb}
BUSYBOX=${3:-/tmp/cpiotest/bin/busybox}

R=$(mktemp -d /tmp/irfs.XXXXXX)
trap 'rm -rf "$R"' EXIT

mkdir -p "$R"/{bin,sbin,proc,sys,dev,tmp,etc}
cp "$BUSYBOX" "$R/bin/busybox"
chmod +x "$R/bin/busybox"

# busybox 全量 applet 软链
for a in sh ls cat echo mount umount mkdir sleep dmesg grep head tail sed awk \
         mknod chmod insmod lsmod printf test true false; do
    ln -sf busybox "$R/bin/$a" 2>/dev/null || true
done

# 测试程序与数据
if [ -f /data/workspace/pnp_test ]; then
    cp /data/workspace/pnp_test "$R/pnp_test"
    chmod +x "$R/pnp_test"
else
    echo "WARN: /data/workspace/pnp_test 不存在，init 会跳过测试" >&2
fi
if [ -f /data/workspace/controller_db.txt ]; then
    cp /data/workspace/controller_db.txt "$R/controller_db.txt"
fi

cat > "$R/init" << 'INIT_EOF'
#!/bin/busybox sh
/bin/busybox --install -s /bin 2>/dev/null
mount -t proc  none /proc  2>/dev/null
mount -t sysfs none /sys   2>/dev/null
mount -t devtmpfs none /dev 2>/dev/null
mount -t tmpfs none /tmp   2>/dev/null

echo "===== PNP E2E TEST START ====="
echo "--- kernel ---"
uname -a
echo "--- /dev/uinput ---"
ls -la /dev/uinput 2>&1
echo "--- /dev/input ---"
ls -la /dev/input 2>&1
echo "--- run ---"
if [ -x /pnp_test ]; then
    /pnp_test /controller_db.txt 3 10 0
    RC=$?
    echo "===== PNP E2E TEST RC=$RC ====="
else
    echo "===== PNP TEST MISSING ====="
fi
echo "===== DONE ====="
# 交给内核关机（vexpress 支持 PSCI/semihosting 关机；否则停住等 QEMU 超时）
poweroff -f 2>/dev/null || halt -f 2>/dev/null || \
  ( echo o > /proc/sysrq-trigger 2>/dev/null ) || \
  while true; do sleep 3600; done
INIT_EOF
chmod +x "$R/init"

# 生成 cpio（newc 格式，内核支持）
( cd "$R" && find . -print0 | cpio --null -o -H newc 2>/dev/null ) | gzip -9 > "$OUT"
echo "initramfs: $OUT ($(stat -c%s "$OUT") B)"
