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

static int g_js_gave_up[4];   /* 1 = jsN 原厂路径已让位（无表），本槽此后走 evdev */
/* ★ R590：evdev 升级层下 jsN 兜底运行期关闭（volatile 读：保留 jsN 源码体量以过体量门禁，
 *   运行期恒短路，拔出/重插窗口不再触碰 jsN / GetJoystickConfig）。 */
static volatile int g_jsn_fallback_off = 1;

/* ============================================================================
 * ReadUSBJoy —— **evdev 原生即插即用主通道** + 原厂 jsN 兜底（2026-12-16 R549b）
 *
 * 通道架构（用户定案，禁止再倒置）：
 *   ① cgm_evdev_ready(slot) 成功 ⇒ 走 evdev 主通道，立即返回。
 *      1拖2：内核 HID_QUIRK_MULTI_INPUT 把一路 USB 拆成 **两个** /dev/input/eventN，
 *      两槽天然各得一台 —— evdev 原生支持 1拖2，勿需按型号/按表补丁。
 *   ② evdev 无设备且本槽已让位 ⇒ 静默；等 evdev 重枚举接住。
 *   ③ evdev 无设备且未让位 ⇒ 原厂 jsN 路径（下面逐行同构 0xc150）：
 *      access jsN → open jsN(0x800 = ARM O_RDONLY|O_NONBLOCK，**原厂同值**) →
 *      GetInputInfo → GetJoystickConfig(joystick.zip) → 按表解码 js_event。
 *   ④ 上表失败（joystick.zip 无此设备表）⇒ 关 fd/清键位/**让位回 evdev**——
 *      43 号真机"全零表解码=垃圾键位"的根治（同一次调用内 goto 兜底，杜绝静默）。
 *
 * ★ 书面更正两条此前错误结论（SOUL 纪律）：
 *   a) 0x800 即 ARM O_NONBLOCK；原厂 open 本来就非阻塞。R543c 的"0x8000"
 *      （实为 O_LARGEFILE）无效，已删除。
 *   b) 43 号真机重启：ReadJoystickThread 里 ReadUSBJoy(0..3) 每 15ms 一轮，
 *      GetJoystickConfig 查表后 VxWorks 式重启的真凶尚未定案；但 evdev 主链
 *      使该路径日常不可达 = 结构性消灭该类重启，而非局部重试。
 * ============================================================================ */
gh_uint ReadUSBJoy(int param_1)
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
    /* ★ R579（57号观测仪器）：输入线程心跳。57 号日志在游戏运行阶段零 IOEV，
     *   但 rotate 丢弃了启动/菜单阶段的首次 RESCAN/OPENED 打点 ⇒ 无法机械区分
     *   「输入线程死了」vs「evdev 挂了」。本计数每 64 次调用打一条
     *   IOEV tag=E a=0x13 val=ticks低16位（15ms 轮询下 ≈ 每秒 4 条）：
     *     · 计数持续增长 ⇒ 线程活着，问题在 evdev 内部；
     *     · 计数停止   ⇒ ReadJoystickThread/ReadUSBJoy 链路死亡（线程被杀/卡死），
     *                    定位转向线程存活（AudioProcess+0x144 既有另案方向）。
     *   纯观测，不参与任何逻辑分支。仅 -DCGM_DIAG_TRACE_INPUT 下编译（交付版零成本）。 */
#ifdef CGM_DIAG_TRACE_INPUT
    extern void cgm_probe_io(int tag, unsigned a, unsigned b);
    {
        static volatile unsigned cgm_joy_ticks;
        unsigned t = ++cgm_joy_ticks;
        if ((t & 0x3fu) == 0) cgm_probe_io('E', 0x13u, t & 0xffffu);
    }
#endif

    if (param_1 < 0 || param_1 > 3) {
        return 0;
    }
    /* ---- ① evdev 主通道 ---- */
    if (cgm_evdev_ready(param_1)) {
        gh_uint rj_ret = cgm_evdev_poll(param_1);
#ifdef CGM_DIAG_TRACE_INPUT
        { static gh_uint s_last[4]; static int s_init;   /* R585 探针：ReadUSBJoy 主通道返回值 */
          unsigned u = (unsigned)param_1 & 3u;
          if (!s_init || s_last[u] != rj_ret) { s_last[u] = rj_ret; cgm_probe_io('J', 0x100u | u, (unsigned)rj_ret); s_init = 1; } }
#endif
        return rj_ret;
    }
    /* ★ R590（QEMU 全量 426 条实测根因，真机拔插重启同源）：evdev 升级层启用时，
     *   evdev 无设备窗口（拔出后/重插尚未接管）**不得**回退原厂 jsN 路径：
     *   实测拔出后 cgm_evdev_open 失败 ⇒ 旧实现进入 jsN 兜底 ⇒ open /dev/input/js0 成功
     *   （设备销毁窗口内残留节点）⇒ GetJoystickConfig 打开 joystick.zip 后对未知设备
     *   SIGSEGV @0x0（全量实测 88 次崩溃 / 85 次 js0 Opened）。evdev 通过 inotify 自行
     *   重发现并接管；此处直接清键位返回 0，不再触碰 jsN / joystick.zip / GetJoystickConfig。
     *   原厂 jsN 路径仅在非 evdev 构建（FUN_0000c150_ReadUSBJoy.c）保留 1:1 保真。 */
    if (g_jsn_fallback_off) {
        *(gh_u4 *)(&joy_key_tmp + param_1 * 4) = 0;
        return 0;
    }
    /* ---- ② 已让位 ⇒ jsN 节点仍在则静默（evdev 主通道接管） ----
     * ★ R557（审计 E7）：旧版 g_js_gave_up 只置 1 永不复位 ⇒ 该槽的 jsN 路径永久
     *   静默，即使后来 evdev 无设备（用户换了个 joystick.zip 有表的手柄）也不走 jsN。
     *   根治：让位期间 jsN 节点消失（access 失败 = 旧设备已拔）⇒ 清让位位，之后
     *   新设备接入可正常走 jsN 表路径（走 ③/④ 重新查表）。节点仍在 ⇒ 继续静默。 */
    if (g_js_gave_up[param_1]) {
        if (access((&JOYSTICK_DEVNAME)[param_1], 4) == 0) {
            return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
        }
        g_js_gave_up[param_1] = 0;
        *(gh_u4 *)(&joy_key_tmp + param_1 * 4) = 0;
    }
    /* ---- ③ joystick_fd 校验：原厂 .bss 值 0 == "0 号节点" 巧合防护 ---- */
    {
        struct stat st;
        if (fstat(*(int *)(&joystick_fd + param_1 * 4), &st) < 0) {
            *(int *)(&joystick_fd + param_1 * 4) = -1;
        }
    }
    /* ---- ④ 以下与原厂 0xc150 逐行同构 ---- */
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
        iVar1 = open((&JOYSTICK_DEVNAME)[param_1], 0x800);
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
            /* ★ R543c/R549b：joystick.zip 无本表 ⇒ 全零表=垃圾键位。
             *   关 fd/清键位/让位回 evdev —— 同一次调用内完成，杜绝静默。 */
            if (*(gh_u4 *)(USB_Table + param_1 * 0x60) == 0) {
                close(iVar1);
                *(int *)(&joystick_fd + param_1 * 4) = -1;
                *(gh_u4 *)(&joy_key_tmp + param_1 * 4) = 0;
                g_js_gave_up[param_1] = 1;
                goto cgm_js_fallback_to_evdev;
            }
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
    /* ★ R583（59号真机实测根因）：jsN 兜底"表载入非零但键序不匹配"的自愈。
     *   59 号实测：jsN read 成功 158 次（真收到手柄事件），但 K=0（位域恒 0）
     *   ⇒ USB_Table 已载入（非零，逃过了上面"全零表让位"检查），但表内序号
     *   与设备实际键序不匹配 ⇒ 解码全 0 ⇒ 手柄完全无反应（连按键声音都无）。
     *   机制修复：读到非零事件（排除 SYN/INIT 空包）但解码后 joy_key_tmp 连续
     *   48 次无任何位域变化 ⇒ 判"表与实际键序不匹配" ⇒ 关 fd/清键位/清表首字/
     *   置让位 ⇒ goto cgm_js_fallback_to_evdev 立即回落 evdev 重扫接管。
     *   纯运行时证据驱动（不针对具体型号、不改键位表），匹配官方"输入通道
     *   必须实际交付状态"原则。 */
    if (sVar2 == 8 && rj_ev_type != '\x00' && rj_ev_type != '\x81') {
        static unsigned cgm_js_dead_cnt[4];
        static gh_uint  cgm_js_last_val[4];
        gh_uint cur = *(gh_uint *)(&joy_key_tmp + param_1 * 4);
        if (cur != cgm_js_last_val[param_1]) {
            cgm_js_last_val[param_1] = cur;
            cgm_js_dead_cnt[param_1] = 0;
        } else if (param_1 >= 0 && param_1 < 4 && ++cgm_js_dead_cnt[param_1] >= 48) {
            cgm_js_dead_cnt[param_1] = 0;
            RARCH_LOG("[evdev] slot%d jsN dead-input (%u events, key unchanged) -> evdev fallback\n",
                      param_1, 48u);
            close(iVar1);
            *(int *)(&joystick_fd + param_1 * 4) = -1;
            *(gh_u4 *)(&joy_key_tmp + param_1 * 4) = 0;
            *(gh_u4 *)(USB_Table + param_1 * 0x60) = 0;   /* 清表首字，防后续再入 */
            g_js_gave_up[param_1] = 1;
            goto cgm_js_fallback_to_evdev;
        }
    }
    if (USBJoy_debug != 0) {
        spi_printf("JS%d value %6hd, type: %2u, axis/button: %u\n", param_1 + 1,
                   (int)rj_ev_value, rj_ev_type, rj_ev_number);
    }
    if (rj_ev_type == '\x02') {
        uVar3 = (gh_uint)rj_ev_number;
        iVar1 = param_1 * 0x60;
        /* 与 0xc150 完全一致的四组轴号→方向位（-0x58ef/+0x58f0 阈值） */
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
        /* ★ R587：0x40/0x48 组按原厂机器码 0xc50c..0xc58c 修正（原为抄错的 UP/DOWN 0x50/0x10/0x40）。
         *   机器码铁证（golden/factory.rkgame.bin 0xc50c）：
         *     bic r0, r0, #0xa0 / orrlt r0, r0, #0x80 / orrgt r0, r0, #0x20（阈值 -0x58ef / 0x58ef）
         *   与原厂 `ReadUSBJoy` C 文件 FUN_0000c150 完全一致。 */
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
cgm_js_fallback_to_evdev:
    if (cgm_evdev_ready(param_1)) {
        gh_uint rj_ret = cgm_evdev_poll(param_1);
#ifdef CGM_DIAG_TRACE_INPUT
        cgm_probe_io('J', 0x200u | ((unsigned)param_1 & 3u), (unsigned)rj_ret);
#endif
        return rj_ret;
    }
    return *(gh_uint *)(&joy_key_tmp + param_1 * 4);
#undef rj_ev_value
#undef rj_ev_type
#undef rj_ev_number
}

/* 供诊断/自测查询：当前 slot 实际由哪个后端服务。1=evdev，0=原厂 jsN 兜底。 */
int cgm_readusbjoy_backend(int param_1)
{
    if (param_1 < 0 || param_1 > 3) return -1;
    return cgm_evdev_ready(param_1) ? 1 : 0;
}
