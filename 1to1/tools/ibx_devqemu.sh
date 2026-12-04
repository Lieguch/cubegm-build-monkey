#!/bin/sh
# ibx_devqemu.sh —— 在 **InstaBox 云机**上跑「设备真 sysroot 的 qemu 启动链检验」
#
# 与 tools/cnb_devqemu.sh 判据完全相同（V1/V2/V3 预登记），只是执行环境从 CNB 云开发
# 换成 InstaBox 微虚拟机（Debian 13 / 4vCPU / qemu-user 10.0.13）。
# 之所以搬迁：CNB 侧 ssh 通道在本机被沙箱拦（读 ~/.ssh 被拒 → rc=255），
# InstaBox 走自家 CLI 的 push/exec，不需要本机 ssh 私钥。
#
# 用法（在云机上）:
#   sh ibx_devqemu.sh setup     # 一次：建设备 sysroot + /sdcard/cubegm + 打印 PT_INTERP
#   sh ibx_devqemu.sh run       # 逐点跑 factory / ours / diag / negctl
# 退出: 0 = 装置与产物都过 V1/V2；2 = 有 FAIL；11 = 前置缺失
set -u

S="${IBX_STAGE:-/data/workspace/ibx_stage/_ibx_stage}"
L="/data/workspace/devqemu.log"
Q="${QEMU:-$(command -v qemu-arm-static || command -v qemu-arm || true)}"
TIMEOUT="${TIMEOUT:-45}"

log() { echo "$@" >>"$L"; }

# ---------------------------------------------------------------- setup
do_setup() {
    : >"$L"
    log "== ibx devqemu setup $(date -u) =="
    log "qemu=$Q"
    [ -n "$Q" ] || { echo "★★ 无 qemu-user ⇒ 装置不可用（fail-closed）"; exit 11; }

    log "--- 建【设备真 sysroot】/arm-root-device ---"
    sudo rm -rf /arm-root-device
    sudo mkdir -p /arm-root-device
    sudo cp -a "$S/golden/device_rootfs_min/." /arm-root-device/ 2>>"$L"
    sudo rm -f /arm-root-device/MANIFEST.sha256
    # 设备上 /lib/ld-linux-armhf.so.3 是指向 ld-2.29.so 的软链；Windows 检出会丢成普通文件
    if [ ! -e /arm-root-device/lib/ld-linux-armhf.so.3 ]; then
        sudo ln -sf ld-2.29.so /arm-root-device/lib/ld-linux-armhf.so.3
    fi
    ls -l /arm-root-device/lib/ld-linux-armhf.so.3 >>"$L" 2>&1

    log "--- 建 /sdcard/cubegm（真机同款工作目录）---"
    sudo rm -rf /sdcard/cubegm
    sudo mkdir -p /sdcard/cubegm
    sudo cp -a "$S/golden/sdcard_min/." /sdcard/cubegm/ 2>>"$L"
    sudo chmod -R a+rwX /sdcard/cubegm
    ls /sdcard/cubegm >>"$L" 2>&1

    log "--- /dev/mem（真机有；沙箱没有 ⇒ 程序崩，但工厂同样崩 ⇒ 环境伪影）---"
    if [ -e /dev/mem ]; then sudo chmod 666 /dev/mem 2>/dev/null; fi
    ls -l /dev/mem >>"$L" 2>&1 || log "  (/dev/mem 不存在)"

    log "--- 真实 PT_INTERP（先把答案写死）---"
    python3 - "$S/golden/factory.rkgame.bin" "$S/build/rkgame.rebuilt.elf" \
              "$S/build/rkgame.diag" "$S/build/_exp/rkgame.rebuilt.pre-interpfix.elf" \
        >>"$L" 2>&1 <<'PYEOF'
import struct, sys
for p in sys.argv[1:]:
    try:
        # ★ 必须读**整个文件**：本方产物的 .interp 被链接脚本放在 p_offset≈4 MB 处
        #   （工厂在 372）。只读前 16 KiB 会得到空串 ⇒ 误判「没有 PT_INTERP」。
        d = open(p, 'rb').read()
    except OSError as e:
        print('%s: <unreadable %s>' % (p, e)); continue
    if d[:4] != b'\x7fELF':
        print('%s: <not ELF>' % p); continue
    phoff = struct.unpack_from('<I', d, 0x1c)[0]
    phentsize = struct.unpack_from('<H', d, 0x2a)[0]
    phnum = struct.unpack_from('<H', d, 0x2c)[0]
    interp = None
    for i in range(phnum):
        o = phoff + i * phentsize
        if struct.unpack_from('<I', d, o)[0] == 3:      # PT_INTERP
            off = struct.unpack_from('<I', d, o + 4)[0]
            sz = struct.unpack_from('<I', d, o + 16)[0]
            interp = d[off:off + sz].rstrip(b'\0').decode('latin1')
    print('%-16s PT_INTERP=%r' % (p.rsplit('/', 1)[-1], interp))
PYEOF
    echo "--- setup 完成 ---" >>"$L"
    cat "$L"
}

# ------------------------------------------------------------------ run
run_point() {
    label="$1"; elf="$2"
    sudo cp "$elf" /sdcard/cubegm/rkgame
    sudo chmod 755 /sdcard/cubegm/rkgame
    sudo rm -rf /sdcard/cubegm/_diag
    e="/tmp/e_$label.txt"
    ( cd /sdcard/cubegm && sudo -E timeout "$TIMEOUT" "$Q" -strace -L /arm-root-device ./rkgame ) \
        >/dev/null 2>"$e"
    rc=$?
    n=$(grep -c . "$e" 2>/dev/null || echo 0)
    log "  [$label] rc=$rc strace_lines=$n"
    # 里程碑（与 R339 同口径，用于「走到哪一步」的可比刻度）
    for m in ld.so.cache driver.so setting.xml /dev/dri rt_sigaction cores .srm; do
        c=$(grep -c -- "$m" "$e" 2>/dev/null || true)
        log "      hit $(printf '%-14s' "$m") ${c:-0}"
    done
    # ★ 只有 **qemu 自己**报的错才算 LOAD-FAILED；被追踪程序里失败的 openat 不算
    if grep -qE '^qemu-arm[a-z0-9-]*:' "$e"; then
        log "      ★ LOAD-FAILED：qemu 无法加载（解释器/依赖不可达）"
        grep -m1 -E '^qemu-arm[a-z0-9-]*:' "$e" | sed 's/^/        /' >>"$L"
        got=LOAD-FAILED
    elif [ "$n" = "0" ]; then
        log "      ★ 无任何输出（连 strace 都没有）⇒ 未进入程序"
        got=NOT-ENTERED
    elif [ "$rc" = "124" ]; then
        log "      RAN-AND-TIMEOUT（活着/忙等）"
        got=RAN
    else
        log "      RAN-AND-DIED rc=$rc"
        got=RAN
    fi
    # ★ 判据按**预登记期望**比对：负对照就必须加载失败，别的点必须能跑
    want="$3"
    if [ "$got" = "$want" ]; then
        log "      VERDICT[$label] PASS（got=$got want=$want）"
    else
        log "      VERDICT[$label] FAIL（got=$got want=$want）"
        VERDICT=FAIL
    fi
    # ★ diag 的自产日志要**当场**收走：下一点的清理会把它删掉
    if [ -d /sdcard/cubegm/_diag ]; then
        if sudo mv /sdcard/cubegm/_diag "/data/workspace/diag_$label" 2>/dev/null; then
            log "      _diag → /data/workspace/diag_$label （$(sudo wc -l < "/data/workspace/diag_$label/trace.log" 2>/dev/null || echo 0) 行 trace）"
            sudo tail -6 "/data/workspace/diag_$label/trace.log" 2>/dev/null | sed 's/^/      d| /' >>"$L"
        fi
    fi
    # 末 12 行 strace，便于和 R339 的人工比对
    tail -12 "$e" | sed 's/^/      | /' >>"$L"
}

do_run() {
    VERDICT=OK
    [ -f "$L" ] || { echo "先跑 setup"; exit 11; }
    log "== run $(date -u) timeout=${TIMEOUT}s =="
    run_point factory "$S/golden/factory.rkgame.bin" RAN
    run_point ours    "$S/build/rkgame.rebuilt.elf"  RAN
    if [ -f "$S/build/rkgame.diag" ]; then run_point diag "$S/build/rkgame.diag" RAN; fi
    # ★ 负对照：PT_INTERP 是 Windows 宿主路径 ⇒ **必须** LOAD-FAILED，
    #   否则说明本装置根本没在检查加载条件（装置坏了）
    if [ -f "$S/build/_exp/rkgame.rebuilt.pre-interpfix.elf" ]; then
        run_point negctl "$S/build/_exp/rkgame.rebuilt.pre-interpfix.elf" LOAD-FAILED
    fi
    log "=== VERDICT=$VERDICT ==="
    cat "$L"
    [ "$VERDICT" = "OK" ] || exit 2
}

case "${1:-}" in
    setup) do_setup ;;
    run)   do_run ;;
    *)     echo "用法: sh ibx_devqemu.sh setup|run" >&2; exit 11 ;;
esac
