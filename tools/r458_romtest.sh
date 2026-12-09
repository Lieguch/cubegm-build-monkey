#!/bin/bash
# R458: ROM 批量成功率测试（K 盘官方 filelist 抽样 27 ROM × 6 core）
# 判据 = 官方 filelist.xml 的 ROM→core 映射（真机口径）；两侧同环境（同 core/同 sysroot/同桩）。
# 每 ROM：autorun 直达 run_game，60s 窗口，抓 debug.log 关键行 + exit。
set -u
cd /sdcard/rk
echo "==== R458 start $(date -u +%FT%TZ) ===="
OURSHA=$(sha256sum build/rkgame.rebuilt.elf | cut -c1-16)
FACSHA=$(sha256sum golden/factory.rkgame.bin | cut -c1-16)
echo "ours=$OURSHA factory=$FACSHA"

# ---- 环境（r456/r457 同款，/ 分区 4.9G 足够；ROM 放 / 不放 /data）----
RD=/tmp/arm-root-device
rm -rf "$RD"; mkdir -p "$RD"
cp -a golden/device_rootfs_min/. "$RD"/
rm -f "$RD/MANIFEST.sha256"
mkdir -p report/stublib report/drmstublib report/alsastublib
CC_ARM="$(python3 -c 'import os,ziglang;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))' 2>/dev/null) cc"
[ -n "$(command -v zig 2>/dev/null)" ] && CC_ARM="zig cc"
CC_ARM="$CC_ARM" sh tools/build_libkms_stub.sh    report/stublib    >/dev/null 2>&1 || echo "[warn] kms"
CC_ARM="$CC_ARM" sh tools/build_libdrm_stub.sh    report/drmstublib >/dev/null 2>&1 || echo "[warn] drm"
CC_ARM="$CC_ARM" sh tools/build_libasound_stub.sh report/alsastublib >/dev/null 2>&1 || echo "[warn] alsa"
CC="$CC_ARM" CGM_ABI_PROBE_BUILD=1 sh tools/build_guest_shim.sh /tmp/r458_shim.so >/dev/null 2>&1 \
  && echo "shim OK $(wc -c < /tmp/r458_shim.so) B" || { echo "FATAL shim"; exit 1; }
mkdir -p /sdcard/cubegm/saves /sdcard/cubegm/states
cp -a golden/sdcard_min/. /sdcard/cubegm/ 2>/dev/null
mkdir -p /sdcard/cubegm/saves /sdcard/cubegm/states

# ---- ROM 清单（ROM_DIR=core 来自官方 filelist）----
MAN=build/_exp/romtest/MANIFEST.tsv
[ -f "$MAN" ] || { echo "FATAL 缺 $MAN"; exit 1; }
ROMLIST_FILE=/tmp/r458_romlist.txt
python3 - "$MAN" > "$ROMLIST_FILE" << 'PYEOF'
import sys
rows=[l.rstrip('\n').split('\t') for l in open(sys.argv[1],encoding='utf-8') if l.strip()]
for r in rows:
    print(r[0]+'\t'+r[1])
PYEOF

run_side() {
  TAG=$1; SRC=$2; ROM=$3; CORE=$4; DIR=${ROM%%/*}
  local name; name=$(basename "$ROM")
  cp -f "$SRC" /sdcard/cubegm/rkgame; chmod +x /sdcard/cubegm/rkgame
  cp -f /tmp/r458_shim.so /sdcard/cubegm/guest_shim.so 2>/dev/null || true
  rm -f /sdcard/cubegm/debug.log
  mkdir -p "/sdcard/$DIR"
  cp -f "build/_exp/romtest/$name" "/sdcard/$DIR/$name"
  # setting.xml：autorun 指向 ROM（同 r457 机制）
  python3 - "$DIR" "$name" << 'PYEOF'
import re, sys
d_,n_ = sys.argv[1], sys.argv[2]
p='/sdcard/cubegm/setting.xml'
d=open(p,'rb').read().decode('utf-8','replace')
tgt='<autorun file="/sdcard/%s/%s" driver="" />' % (d_,n_)
d2=re.sub(r'<autorun[^>]*/>',tgt,d,count=1)
if d2==d: d2=d.replace('</savestatehotkey>','</savestatehotkey>'+tgt,1)
if '<logfile>' in d2:
    d2=re.sub(r'<logfile>[^<]*</logfile>','<logfile>/sdcard/cubegm/debug.log</logfile>',d2,count=1)
else:
    d2=d2.replace('<config','<logfile>/sdcard/cubegm/debug.log</logfile><config',1)
open(p,'wb').write(d2.encode('utf-8'))
PYEOF
  local LIBP="/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib:$RD/usr/lib:$RD/lib"
  ( cd /sdcard/cubegm && timeout 60 qemu-arm-static -L "$RD" -cpu cortex-a7 -strace \
      -E LD_PRELOAD=/sdcard/cubegm/guest_shim.so \
      -E LD_LIBRARY_PATH="$LIBP" \
      -E PATH=/sdcard/rk/report/alsastublib:/sdcard/rk/report/drmstublib:/sdcard/rk/report/stublib \
      -E HOME=/tmp -E TMPDIR=/tmp -E LC_ALL=C -E LANG=C \
      /sdcard/cubegm/rkgame > /tmp/r458_so_$TAG.txt 2> /tmp/r458_se_$TAG.txt )
  local ex=$?
  local dsize=0
  [ -f /sdcard/cubegm/debug.log ] && dsize=$(wc -c < /sdcard/cubegm/debug.log)
  # 关键证据抽取
  local use unsup openfail srmsav
  use=$(grep -ac "use .* to run" /sdcard/cubegm/debug.log 2>/dev/null || echo 0)
  unsup=$(grep -ac "unsupport\." /sdcard/cubegm/debug.log 2>/dev/null || echo 0)
  openfail=$(grep -ac "open .*fail" /sdcard/cubegm/debug.log 2>/dev/null || echo 0)
  srmsav=$(ls /sdcard/cubegm/saves/"$DIR"/*.srm 2>/dev/null | wc -l)
  # ★ 每 ROM 落盘 debug.log（否则被下一 ROM 覆盖，事后无法归因）
  [ -f /sdcard/cubegm/debug.log ] && cp -f /sdcard/cubegm/debug.log "/tmp/r458_dbg_${TAG}_${name%.zip}.log" 2>/dev/null
  echo "$TAG|$name|$CORE|exit=$ex|debug=${dsize}B|use=$use|unsup=$unsup|openfail=$openfail|srm=$srmsav"
}

echo "=== 逐 ROM 跑（factory 与 rebuild 各一次）==="
# ★ dash 兼容：$'\t' 是 bash 特性；dash 里用 TAB 字面量
TAB=$(printf '\t')
while IFS="$TAB" read -r ROM CORE; do
  echo "---- ROM: $ROM  core: $CORE ----"
  run_side factory golden/factory.rkgame.bin "$ROM" "$CORE"
  run_side rebuild build/rkgame.rebuilt.elf "$ROM" "$CORE"
done < "$ROMLIST_FILE"

echo "==== R458 end $(date -u +%FT%TZ) ===="