#!/bin/sh
# fetch_kmods.sh —— 取「同版本内核」的真实模块集（DRM/声卡/输入），供沙箱使用。
#
# 为什么需要：真机 rootfs 里**没有** /lib/modules（原厂内核把这些驱动 built-in）。
# 本沙箱用 **与内核同版本同构建** 的 Alpine lts 模块，让 rkgame 面对的是
# **真实的内核驱动**（virtio-gpu / snd-dummy / joydev / uinput…），而不是被伪造成功。
#
# ★★★ R523 根修：版本号**不得硬编码**。
#   事故：本脚本原写死 `KV="6.12.110-0-lts"`，而 Alpine netboot 的 modloop
#   已滚到 `6.12.115-0-lts` ⇒ `find -name "$KV"` 找不到 ⇒ 报 "★ 找不到 ... 模块目录"
#   ⇒ 后续所有依赖 uinput 的测试全部无法进行。
#   根因：netboot 的 `modloop-lts` 与 `vmlinuz-lts` 是同一次构建的产物，但**版本号随时间漂移**，
#   任何写死的版本号都会在某天失效。
#   修法：解包后**从 modloop 内部读出版本目录名**（`modules/<ver>` 是唯一真相），
#   不再做任何假设；若给了 `$2`/`$CGM_KV` 则用它做校验（不匹配就报错，防止内核与模块错配）。
#
# 用法: sh tools/fetch_kmods.sh <destdir> [期望的内核版本，可选]
set -u
DEST="${1:?usage: fetch_kmods.sh <destdir> [kernel-version]}"
WANT_KV="${2:-${CGM_KV:-}}"
NB="https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/armv7/netboot"
mkdir -p "$DEST"

# 已缓存：$DEST 下若已有唯一的 <ver> 目录，直接复用（但仍校验 WANT_KV）
CACHED=$(find "$DEST" -maxdepth 1 -type d -name '*-lts' 2>/dev/null | head -1)
if [ -n "$CACHED" ]; then
    KV=$(basename "$CACHED")
    if [ -n "$WANT_KV" ] && [ "$WANT_KV" != "$KV" ]; then
        echo "  ★ 缓存版本 $KV 与期望 $WANT_KV 不符 ⇒ 删除缓存重新下载"
        rm -rf "$CACHED"
    else
        echo "  复用缓存 $DEST/$KV（$(find "$CACHED" -name '*.ko' | wc -l) 个 .ko）"
        ls "$CACHED" | head -6 | sed 's/^/    /'
        exit 0
    fi
fi

echo "  下载 modloop-lts（Alpine netboot 模块全集）..."
curl -sfL --max-time 300 -o /tmp/modloop-lts "$NB/modloop-lts" || { echo "  ★ modloop 下载失败"; exit 11; }
echo "  modloop $(stat -c%s /tmp/modloop-lts) B"
rm -rf /tmp/ml; mkdir -p /tmp/ml
# ★ R561d（CI 实测）：失败原因必须可见。ubuntu-22.04 自带 squashfs-tools 4.5
#   对 Alpine modloop（xz + arm/armthumb BCJ 过滤器）解包失败（R561 CI 首跑实际症状：
#   `★ 解包失败` 被吞成一行 ⇒ guest 无 uinput ⇒ EV3 CREATE=0）。
#   先把 unsquashfs 的错误留在 stderr 日志里，再尝试 4.6/fork：若 CI 镜像解不了，
#   就打印版本与错误，让门禁 fail-closed 而不是"看起来只是没模块"。
#   用法不变；CI 侧需确保 squashfs-tools 支持 xz BCJ（apt 4.5 支持 xz；仅 4.5.1+ 才
#   带 BCJ —— 若不支持，门禁会在这里显式报错，不再静默）。
USQ_LOG="${TMPDIR:-/tmp}/unsquashfs_modloop.err"
if ! unsquashfs -q -no-xattrs -d /tmp/ml /tmp/modloop-lts >/dev/null 2>"$USQ_LOG"; then
    echo "  ★ 解包失败（unsquashfs $(unsquashfs -version 2>&1 | head -1 | cut -c1-60)）"
    head -3 "$USQ_LOG" 2>/dev/null | sed 's/^/    /'
    exit 12
fi

# ★ 版本目录名的唯一真相：modloop 内的 modules/<ver>
KV=$(ls /tmp/ml/modules/ 2>/dev/null | grep -E -- '-lts$' | head -1)
[ -n "$KV" ] || { echo "  ★ modloop 内找不到 modules/*-lts 目录"; ls /tmp/ml 2>/dev/null | head -5 | sed 's/^/    /'; exit 13; }
SRC="/tmp/ml/modules/$KV"
[ -d "$SRC" ] || { echo "  ★ 目录不存在: $SRC"; exit 13; }

if [ -n "$WANT_KV" ] && [ "$WANT_KV" != "$KV" ]; then
    echo "  ★★ 版本错配：内核声称 $WANT_KV，modloop 实为 $KV"
    echo "     这会让 insmod 全部失败（vermagic 不符）⇒ 处死而不是带病继续"
    exit 14
fi

cp -a "$SRC" "$DEST/$KV"
echo "  已放入 $DEST/$KV（$(find "$DEST/$KV" -name '*.ko' | wc -l) 个 .ko）"
ls "$DEST/$KV" | head -6 | sed 's/^/    /'
