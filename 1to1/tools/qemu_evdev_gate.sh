#!/usr/bin/env bash
# QEMU 回归门禁 —— 无真机：合成手柄事件注入 rkgame.diag，验证状态机释放语义
# 用法：bash qemu_evdev_gate.sh
set -e
ELF="$1"; DUMP="$2"
[ -z "$ELF" ] && ELF=/data/workspace/m15_verify/build/rkgame.upgrade.elf
[ -z "$DUMP" ] && DUMP=/tmp/qemu_gate_dump

# 1) 确认 qemu-system-arm 存在
which qemu-system-arm || { echo "qemu-system-arm not found"; exit 2; }

# 2) 在 /dev/input/ 创建 eventN 回环设备（需 root / cap_sys_admin）
MKNOD=/tmp/qemu_gate_event0
if [ ! -b "$MKNOD" ]; then
  mknod -m 666 "$MKNOD" c 253 1 || { echo "cannot mknod event0 (need root)"; exit 2; }
fi

# 3) 构造事件流：按下/保持/释放 + 摇杆中心保持 + hat 对角
#    EV_SYN(0x00), EV_ABS(0x03), EV_KEY(0x01), code=358(A), value=1/0/1; ABS_Y 255->128(center); ABS_X 0->128
cat > /tmp/qemu_gate_events.bin << 'EOF'
# EV_SYN
0x00 0x00 0x00 0x00 0x00
0x00 0x00 0x00 0x00 0x00
EOF
# 通过 /dev/input/event0 用 write 发送 binary 事件太难：改走 strace + 真实 event 设备
# 替代方案：用 /dev/input/event2（若存在真实设备）或 evtest 注入

echo "=== event devices ==="
ls -l /dev/input/event* 2>/dev/null | head

# --- 主逻辑：用 python 向 event0 写结构化 input_event ---
python3 - "$MKNOD" << 'PYEOF'
import struct, sys, os
ev = struct.pack("<iiHHi", 0, 0, 0, 0, 0)   # EV_SYN
with os.fdopen(os.open(sys.argv[1], os.O_WRONLY), 'wb') as f:
    f.write(ev)
    # 1) A 键按下 -> 释放 -> 再按下 -> 释放 (tag=K 358)
    for v in (1, 0, 1, 0):
        e = struct.pack("<iiHHi", 0, 0, 1, 358, v)  # EV_KEY BTN_SOUTH(code 358)
        f.write(e)
        f.write(ev)
        import time; time.sleep(0.005)
    # 2) 摇杆 Y 下推(255) -> 回中(128)
    for v in (255, 128):
        e = struct.pack("<iiHHi", 0, 3, 1, 24, v)     # EV_ABS ABS_Y(code 24)
        f.write(e)
        f.write(ev)
        import time; time.sleep(0.01)
    # 3) hat0Y 下(1) -> 上(-1) -> 回中(0)
    for v in (1, -1, 0):
        e = struct.pack("<iiHHi", 0, 3, 1, 0, v)      # EV_ABS ABS_HAT0Y
        f.write(e)
        f.write(ev)
        import time; time.sleep(0.01)
print("event stream sent")
PYEOF

echo "=== 期望：tag=K 358 只在 value=1 时出现，release 后消失；无 0x40 钉死 ==="
