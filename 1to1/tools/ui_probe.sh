#!/bin/bash
# R323 推演 v2：完整 inner env + -R 限定 guest VA
R="$1"; TAG="$2"; BUDGET="${3:-0}"; OUT="/tmp/uiprobe_$TAG.log"
HEX="00000000010001000000000000000100000000000100010100000000000001010000000001000102000000000000010200000000010001030000000000000103000000000100010400000000000001040000000001000105000000000000010500000000010001060000000000000106000000000100010700000000000001070000000001000108000000000000010800000000010001090000000000000109000000000100010a000000000000010a000000000100010b000000000000010b000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107000000000100010600000000010001070000000001000106000000000100010700000000010001060000000001000107"
cd /sdcard/cubegm
timeout 30 qemu-arm-static -L /arm-root-device -cpu cortex-a7 -strace \
  -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
  -E LD_LIBRARY_PATH=/data/workspace/rkgame-1to1/1to1/report/alsastublib:/data/workspace/rkgame-1to1/1to1/report/drmstublib:/data/workspace/rkgame-1to1/1to1/report/stublib:/arm-root-device/usr/lib:/arm-root-device/lib \
  -E PATH=/arm-root-device/usr/bin:/usr/bin:/bin \
  -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
  -E CGM_INPUT_HEX=$HEX -E CGM_INPUT_FILL=65536 \
  -E CGM_KEY2_SEED=1 -E CGM_KEY2_HOOK=1 -E CGM_KEY2_PROBE=1 \
  -E CGM_USB_VID=20bc -E CGM_USB_PID=5500 -E CGM_USB_VER=0111 -E CGM_MMAP_BUDGET=$BUDGET \
  /sdcard/cubegm/rkgame > /dev/null 2> "$OUT" < /dev/null
EC=$?
echo "--- R=$R tag=$TAG exit=$EC ---"
FDs=$(grep -a "ui_cn.zip" "$OUT" | grep -oE "\) = [0-9]+$" | grep -oE "[0-9]+$" | sort -u)
for f in $FDs; do
  grep -a "read($f," "$OUT" | grep -oE " = [0-9]+$" | awk -v fd=$f '{s+=$2; n++} END {if(n>0) print "zip fd="fd" reads="n" total="s}'
done
grep -aE "SIGSEGV|SIGABRT|uncaught" "$OUT" | head -2
grep -acE "ENOMEM|Cannot allocate memory" "$OUT" | sed 's/^/ENOMEM: /'
