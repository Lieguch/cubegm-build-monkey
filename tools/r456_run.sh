#!/bin/bash
# R456: QEMU 全量启动链实跑（原厂启动链 + 最新复刻产物）
# 入口与 CI step 5-12 同款；输出启动链阶段定位报告
set -e
cd /sdcard/rk
echo "==== R456 start $(date -u +%FT%TZ) ===="

# 1. 构建最新产物（CI step 10 同款）
rm -f build/rkgame.rebuilt.elf
PY=python3 sh tools/link_full.sh > /tmp/r456_build.log 2>&1 || {
  echo "FATAL build"; tail -20 /tmp/r456_build.log; exit 1; }
echo "ours    sha256_16 = $(sha256sum build/rkgame.rebuilt.elf | cut -c1-16)  size=$(stat -c%s build/rkgame.rebuilt.elf)"
echo "factory sha256_16 = $(sha256sum golden/factory.rkgame.bin | cut -c1-16)"

# 2. qemu env + 设备 sysroot（CI step 5/6 同款；无 sudo => 用户可写路径）
RT=/tmp/arm-root; RD=/tmp/arm-root-device
rm -rf "$RT" "$RD"
PY=python3 sh tools/ci_qemu_env.sh "$RT" >> /tmp/r456_build.log 2>&1 || { echo "FATAL qemu env"; tail -10 /tmp/r456_build.log; exit 1; }
mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/
rm -f "$RD/MANIFEST.sha256"
mkdir -p /tmp/cubegm/saves /tmp/cubegm/states
echo "device sysroot files = $(find "$RD" -type f | wc -l)"

# 3. 启动链行为采集 + 硬门禁差分（CI step 12 同款）
rm -rf report/qemu && mkdir -p report/qemu
SYSROOT=$RD CGM_WORK=/tmp/cubegm CGM_TIMEOUT=30 \
CGM_LIBKMS_STUB=1 CGM_DRM_STUB=1 CGM_ALSA_STUB=1 CGM_KEY2_SEED=1 CGM_KEY2_HOOK=1 \
BT_PROBE_SKIP=1 sh tools/ci_qemu_behav.sh build/rkgame.rebuilt.elf golden/factory.rkgame.bin report/qemu \
  > /tmp/r456_diff.log 2>&1
echo "diff rc=$?"
tail -50 /tmp/r456_diff.log
echo "==== R456 end $(date -u +%FT%TZ) ===="
