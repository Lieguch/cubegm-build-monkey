#!/bin/sh
# ============================================================
# cgm_exclude_list.sh —— 升级层替换原厂实现时的**排除清单唯一来源**
# （纪律 69：同一规则禁止写两处。三处构建脚本只 source 本文件，不各自重述）
#
# 背景：`src/upgrade/` 里的某些文件是**整函数替换**原厂实现的（不是钩子）。
#   典型：readusbjoy_evdev.c 提供 `ReadUSBJoy`，取代
#         src/proprietary/input/FUN_0000c150_ReadUSBJoy.c。
#   若两份同时编译 ⇒ duplicate symbol；若只排除原厂却不加替换 ⇒ undefined symbol。
#   ⇒ 必须成对管理：**排除谁** + **替代者是谁**，只在下面这张表里写一次。
#
# 需要外部提供：
#   $CGM_UP_ANY —— 0/1（1 = 需要编译 src/upgrade/*.c；由 cgm_upgrade_flags.sh 产出）
#
# 产出：
#   CGM_EXCLUDE_BASES —— 空格分隔的**原厂源文件基名**（不含 .c），构建时跳过
#   CGM_REPLACE_MSGS —— 人类可读的替换说明（打印用）
#
# 用法（三处构建脚本统一）：
#   . tools/cgm_exclude_list.sh
#   case " $CGM_EXCLUDE_BASES " in *" $base "*) continue ;; esac
# ============================================================
CGM_EXCLUDE_BASES=""
CGM_REPLACE_MSGS=""

# 表项 1：ReadUSBJoy —— 原厂 jsdev HAL 换成 evdev 主通道（根治手柄即插即用）
#   判据来源：内核 drivers/input/joydev.c 的 joydev_connect() 用两遍扫描把 keycode
#   压缩成稠密序号，与原厂 joystick.zip 手工表的编号语义不同 ⇒ 表外设备必然错位。
if [ "${CGM_UP_ANY:-0}" = "1" ]; then
    CGM_EXCLUDE_BASES="$CGM_EXCLUDE_BASES FUN_0000c150_ReadUSBJoy"
    CGM_REPLACE_MSGS="$CGM_REPLACE_MSGS |_ReadUSBJoy: FUN_0000c150_ReadUSBJoy.c -> upgrade/readusbjoy_evdev.c"
fi

# 追加新替换项时，**只在这里加一行**；三处构建脚本无需改动。
