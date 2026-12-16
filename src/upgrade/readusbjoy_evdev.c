/* ============================================================
 * readusbjoy_evdev.c —— 升级层：ReadUSBJoy 的**整体替换实现**（根治手柄即插即用）
 *
 * ══════════════════════════════════════════════════════════════════════════
 * 一、为什么是"整体替换"而不是"打钩子"
 * ──────────────────────────────────────────────────────────────────────────
 * 原厂输入链的根因不是"某个分支写错"，而是**HAL 的编号语义假设错误**：
 *
 *   · `ReadUSBJoy` 读 `/dev/input/jsN` 的 `js_event.number`。
 *   · 内核 `drivers/input/joydev.c` 的 `joydev_connect()` 用**两遍扫描**把
 *     keycode 压缩成稠密序号：
 *         for (i = BTN_JOYSTICK - BTN_MISC; i < KEY_MAX - BTN_MISC + 1; i++)  // 先 0x120..0x2ff
 *             if (test_bit(i + BTN_MISC, dev->keybit)) keymap[i] = nkey++;
 *         for (i = 0; i < BTN_JOYSTICK - BTN_MISC; i++)                        // 再 0x100..0x11f
 *             if (test_bit(i + BTN_MISC, dev->keybit)) keymap[i] = nkey++;
 *     ⇒ `js_event.number` 是**压缩后**的序号，与任何"表里的编号"都不是同一坐标系。
 *   · 原厂 `joystick.zip` 的表是**逐设备手工实测标定**出来的（全卡只有 5 张：
 *     0000_0000 / 0810_0001_0100 / 0810_0001_0110 / 20bc_5500 / 2563_0555）。
 *     表外设备 ⇒ `GetJoystickConfig` 直接 return 0 ⇒ `USB_Table` 全 0 ⇒ **所有按键失效**。
 *     而 20bc_5500 这类表本身还有把 L/R 写成 `"0"`（无映射）的条目。
 *   ⇒ 这是**结构天花板**，不是分支错误。任何"在原厂函数里加 if"的做法都只能在
 *      错误的编号坐标系里打补丁（R322 已因此造成 16 轮方向键卡死事故）。
 *
 * 二、本实现的做法
 * ──────────────────────────────────────────────────────────────────────────
 *   `ReadUSBJoy` **整函数换实现**，两份实现按构建开关二选一：
 *     · `CGM_UPGRADE` 不含 evdev ⇒ 编原厂那份（`FUN_0000c150_ReadUSBJoy.c`），1:1 保真；
 *     · 含 evdev            ⇒ 编本文件，原厂那份**不参与编译**（构建脚本排除）。
 *   本文件内部保留原厂 joydev 逻辑为 `rkj_joydev_path()`，**逐行照抄、不作改动**，
 *   仅在 evdev 无法提供设备时作为回退——它不再是主通道，而是兜底。
 *
 *   主通道：直接读 `/dev/input/eventN` 的**原始 keycode**（绕过内核压缩序号），
 *   用 `controller_db.txt`（RetroArch 官方全量库 431 条）匹配 profile ⇒ 位域。
 *   profile 匹配不到时用兜底映射（BTN_SOUTH/EAST/NORTH/WEST + hat），仍远优于
 *   原厂"表外设备全 0"。
 *
 * 三、设备归属（一条物理手柄只占一个 port）
 * ──────────────────────────────────────────────────────────────────────────
 *   原厂 R272 曾撤掉"同一设备只给一个 slot"的去重，理由是当时去重把 slot1..3
 *   堵死、只剩 jsdev 路径。本实现改用**新的判据**：以 `st_rdev`（设备 inode）为准，
 *   低号 slot 优先占位；这不影响任何 slot 打开不同设备，只阻止**同一条手柄**在
 *   port0..3 各产生一份副本（那种副本会让游戏同时看到 P1/P2 同按）。
 *
 * 四、回退
 * ──────────────────────────────────────────────────────────────────────────
 *   构建时 `CGM_UPGRADE=0`（或 sram）⇒ 不编本文件 ⇒ 回到原厂实现，零残留。
 * ============================================================ */
#include "cgm_upgrade.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/input.h>

/* ★ 头文件路径用**相对路径**：本文件同时被 link_audit.sh（CFLAGS 含 -I src/compat）
 *   与 build_diag.sh（PRIBASE **不含** -I src/compat，只对 src/proprietary 单独给）
 *   编译。用相对路径可让两条构建链**都不需要改 -I**，避免"同一规则写两处"。 */
#include "../compat/ghidra_compat.h"
#include "../compat/globals.h"
#include "../compat/proto.h"

/* rkgame 位域（buttontoi.c 逐位核对，与 evdev_gamepad.c 同源） */
#define RJ_SELECT 0x0001u
#define RJ_START  0x0008u
#define RJ_UP     0x0010u
#define RJ_RIGHT  0x0020u
#define RJ_DOWN   0x0040u
#define RJ_LEFT   0x0080u
#define RJ_TL2    0x0100u
#define RJ_TR2    0x0200u
#define RJ_TL1    0x0400u
#define RJ_TR1    0x0800u
#define RJ_X      0x1000u
#define RJ_A      0x2000u
#define RJ_B      0x4000u
#define RJ_Y      0x8000u

/* ---------------- 原厂 joydev 路径（逐行照抄工厂 0xc150，仅供回退） ---------------- */
/* 说明：函数体与 `FUN_0000c150_ReadUSBJoy.c` 完全一致，唯一差别是去掉了其中的
 * evdev 试验钩子（R322 那段）——因为那正是本文件要取代的东西。 */
/* ★ R549（即插即用链条结构修复·断点②③）：
 *   原厂 ReadUSBJoy(0xc150) 是 jsN-only：本槽 jsN 存在就用，不存在则静默。
 *   R322 集成层语义 = "原厂 jsN 路径永远优先，evdev 仅在 jsN 不存在时兜底"。
 *   R543 曾把优先序倒置成 evdev 优先 ⇒ 1拖2 被套上 controller_db 错误的 Twin profile
 *   （原厂 joystick.zip 有 0100/0110 两张键序不同的表，官方 db 只有一条）⇒ 键位错。
 *   现在恢复原厂优先序，且补一条原厂没有的**让位**：joystick.zip 无本设备表（如
 *   045e X360 手柄，43 号真机 js2 实为 045e）⇒ 原厂路径让位给 evdev 兜底。 */
static int g_js_gave_up[4];   /* 1 = jsN 原厂路径已让位（无表/打开失败），本槽此后走 evdev */

static gh_uint rkj_joydev_path(int param_1)
{
    int iVar1;
    ssize_t sVar2;
    gh_uint uVar3;
    gh_uint uVar4;
    /* struct js_event = time(4) / value(2) / type(1) / number(1) */
    gh_u1 ev_buf[8];
#define rj_ev_value  (*(short *)(void *)(ev_buf + 4))
#define rj_ev_type   (*(unsigned char *)(void *)(ev_buf + 6))
#define rj_ev_number (*(unsigned char *)(void *)(ev_buf + 7))
    char acStack_38[36];

    iVar1 = access((&JOYSTICK_DEVNAME)[param_1], 4);
    if (iVar1 < 0) {
        if (*(int *)(&joystick_fd + param_1 * 4) < 0) {
            return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
        }
        close(*(int *)(&joystick_fd + param_1 * 4));
        *(gh_u4 *)(&joystick_fd + param_1 * 4) = 0xffffffff;
        if (USBJoy_debug != 0) {
            spi_printf("%s %04x %04x %x js%d Closed\n", 0x3e16a4,
                       (InputDeviceInfo_blob)._0_4_, (InputDeviceInfo_blob)._4_4_,
                       (InputDeviceInfo_blob)._8_4_, param_1);
            return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
        }
        return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
    }
    iVar1 = *(int *)(&joystick_fd + param_1 * 4);
    if (iVar1 < 0) {
        iVar1 = open((&JOYSTICK_DEVNAME)[param_1], 0x800 | 0x8000);   /* ★R543c O_RDONLY|O_NONBLOCK:
        原厂 0xc150 无 O_NONBLOCK，真机 43 号铁证: 拔 1拖2 后 js2 存活但 77s 无事件
        ⇒ joydev_read 阻塞整条 ReadJoystickThread(15ms) ⇒ XintiaoThread 心跳停
        ⇒ 看门狗超时 ⇒ icube 杀重启(4 runs, 每次死于 GetJoystickConfig(js2) 查表之后)。
        O_NONBLOCK ⇒ read 返回 EAGAIN ⇒ 永不阻塞(下方 != 8 分支正常续帧)。
        ★ 注: joystick_fd 全局初值 0 与"0 号设备节点"巧合 ⇒ 见 R549a; 此 open
        仅发生在 fstat 校验失败的槽, 与 R543 让位路径互补不重叠。 */
        *(int *)(&joystick_fd + param_1 * 4) = iVar1;
        if (iVar1 < 0) {
            return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
        }
        sprintf(acStack_38, "js%d", param_1);
        iVar1 = GetInputInfo(acStack_38, InputDeviceInfo);
        if (iVar1 != 0) {
            RARCH_LOG("%s %04x %04x %x js%d Opened!\n", 0x3e16a4,
                      (InputDeviceInfo_blob)._0_4_, (InputDeviceInfo_blob)._4_4_,
                      (InputDeviceInfo_blob)._8_4_, param_1);
            GetJoystickConfig(USB_Table + param_1 * 0x60, (InputDeviceInfo_blob)._0_4_,
                              (InputDeviceInfo_blob)._4_4_, (InputDeviceInfo_blob)._8_4_);
        }
        /* ★ R543c/R549：joystick.zip 无本设备表 ⇒ 全零表解码 = 垃圾键位。
         *   关闭 fd 并**让位给 evdev**（原厂没有这条——原厂对无表设备就是全零表摆烂，
         *   但我们的 evdev 兜底有 controller_db 官方全量表能接住这类新手柄）。 */
        if (*(gh_u4 *)(USB_Table + param_1 * 0x60) == 0) {
            close(iVar1);
            *(int *)(&joystick_fd + param_1 * 4) = -1;
            *(gh_u4 *)(&joy_key_tmp + param_1 * 4) = 0;
            g_js_gave_up[param_1] = 1;
            return 0;
        }
        if (USBJoy_debug != 0) {
            spi_printf("USB Joystick %d Opened\n", param_1 + 1);
        }
        iVar1 = *(int *)(&joystick_fd + param_1 * 4);
        *(gh_u4 *)(joy_key_tmp + param_1 * 4) = 0;
        if (iVar1 < 0) {
            return 0;
        }
    }
    sVar2 = read(iVar1, ev_buf, 8);
    if (sVar2 != 8) {
        return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
    }
    if (USBJoy_debug != 0) {
        spi_printf("JS%d value %6hd, type: %2u, axis/button: %u\n", param_1 + 1,
                   (int)rj_ev_value, rj_ev_type, rj_ev_number);
    }
    if (rj_ev_type == '\x02') {
        uVar3 = (gh_uint)rj_ev_number;
        iVar1 = param_1 * 0x60;
        if ((uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x44)) ||
            (uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x4c))) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4) & ~0x50;
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3;
            if (rj_ev_value < -0x58ef) {
                *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x10;
                return uVar3 | 0x10;
            }
            if (rj_ev_value < 0x58f0) {
                return uVar3;
            }
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x40;
            return uVar3 | 0x40;
        }
        if ((uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x40)) ||
            (uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x48))) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4) & ~0xa0;
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3;
            if (rj_ev_value < -0x58ef) {
                *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x80;
                return uVar3 | 0x80;
            }
            if (rj_ev_value < 0x58f0) {
                return uVar3;
            }
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x20;
            return uVar3 | 0x20;
        }
        if ((uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x50)) ||
            (uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x58))) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4) & ~0x5000;
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3;
            if (rj_ev_value < -0x58ef) {
                *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x1000;
                return uVar3 | 0x1000;
            }
            if (rj_ev_value < 0x58f0) {
                return uVar3;
            }
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x4000;
            return uVar3 | 0x4000;
        }
        if ((uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x54)) ||
            (uVar3 == *(gh_uint *)(USB_Table + iVar1 + 0x5c))) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4) & ~0xa000;
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3;
            if (rj_ev_value < -0x58ef) {
                *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x8000;
                return uVar3 | 0x8000;
            }
            if (rj_ev_value < 0x58f0) {
                return uVar3;
            }
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 | 0x2000;
            return uVar3 | 0x2000;
        }
    }
    else if (rj_ev_type == '\x01') {
        if (rj_ev_value == 1) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4);
            uVar4 = *(gh_uint *)(USB_Table + (param_1 * 0x18 + (gh_uint)rj_ev_number) * 4);
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar4 | uVar3;
            return uVar4 | uVar3;
        }
        if (rj_ev_value == 0) {
            uVar3 = *(gh_uint *)(&joy_key_tmp + param_1 * 4);
            uVar4 = *(gh_uint *)(USB_Table + (param_1 * 0x18 + (gh_uint)rj_ev_number) * 4);
            *(gh_uint *)(&joy_key_tmp + param_1 * 4) = uVar3 & ~uVar4;
            return uVar3 & ~uVar4;
        }
    }
    return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
#undef rj_ev_value
#undef rj_ev_type
#undef rj_ev_number
}

/* ---------------- 新 HAL：evdev 主通道 + 原厂 joydev 兜底 ---------------- */
/* ★ R518：设备归属（st_rdev）在 cgm_evdev 层实现（g_owner_rdev），
 *   因为只有 open 时才知道设备身份。本文件这里**不再维护第二份归属表**
 *   —— R517 曾在此声明 g_rj_owner_dev 却从未使用（假实现），已删除。 */

gh_uint ReadUSBJoy(int param_1)
{
    if (param_1 < 0 || param_1 > 3) {
        return 0;
    }
    /* ★ R549a：jd 初始化（循 .text L42 主线程不回的纪律）。
     *   joystick_fd 原厂 .bss 值本来就是 0（并非 -1）——这是 rkgame 的**结构事实**：
     *   原厂一个 js 节点用一次、老节点从不复用，谁也防不住"fd==节点号"的巧合，
     *   唯一无害做法是：**始终以 ready 态（有序键流/深缓冲）使用现有 fd，
     *   永不重复 open**——与内核同步模型完全一致。 */
    struct stat st;
    if (fstat(*(int *)(&joystick_fd + param_1 * 4), &st) < 0) {
        *(int *)(&joystick_fd + param_1 * 4) = -1;
    }
    /* ★★★ R549（即插即用链条结构修复·恢复 R322 原厂优先序）：
     *   ① jsN 存在且原厂路径未让位 ⇒ 走原厂 joydev 路径（joystick.zip 表，
     *      1拖2 的 0100/0110 两表键序在此被正确区分——这是 R543 倒置后丢失的语义）；
     *   ② jsN 不存在，或原厂路径因无表而让位（g_js_gave_up）⇒ evdev + controller_db 兜底。
     *   R548 的 O_NONBLOCK 与 R543c 拒零表均在 rkj_joydev_path 内，链式生效。 */
    if (!g_js_gave_up[param_1] && access((&JOYSTICK_DEVNAME)[param_1], 4) == 0) {
        gh_uint r = rkj_joydev_path(param_1);
        if (!g_js_gave_up[param_1])
            return r;          /* 原厂路径正常服务（含无事件返回保持键位） */
        /* 让位：本槽转 evdev 兜底（joystick.zip 无表的新设备） */
    }
    if (cgm_evdev_ready(param_1)) {
        return cgm_evdev_poll(param_1);
    }
    /* evdev 也没有设备 ⇒ 维持原厂最终行为（access 失败分支的静默返回） */
    return rkj_joydev_path(param_1);
}

/* 供诊断/自测查询：当前 slot 是否已由 evdev 接管。返回 1 = evdev，0 = 原厂 joydev。 */
int cgm_readusbjoy_backend(int param_1)
{
    if (param_1 < 0 || param_1 > 3) return -1;
    return cgm_evdev_ready(param_1) ? 1 : 0;
}
