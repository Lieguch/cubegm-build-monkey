/* ============================================================
 * jsn_test.c —— QEMU 复现「jsN 兜底路径命中表后进程消失」实验台
 *
 * 背景（真机 43/45 号铁证）：
 *   43 号：GetJoystickConfig 查 045e_028e 未命中 → 进程死。
 *   45 号：GetJoystickConfig 查 0810_0001_0110 命中 → UnzipItem 解压 43B → 进程死。
 *   两次都在 GetJoystickConfig 返回附近断裂，无 crash/EXIT 记录。
 *   本程序在真实内核 + 真实 joydev + 真实 joystick.zip 下，走**原厂兜底路径**
 *   （evdev 无设备 → access jsN → open → GetInputInfo → GetJoystickConfig），
 *   判定：进程在解压后是否存活并能继续 read。
 *   直接调用产品 ReadUSBJoy(0..3)（rebuild entry），用计数器观测回退次数。
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>

/* 产品全局（由 factory_local.o 提供） */
extern unsigned char joy_key[16];

/* 产品 .o 引用 RARCH_LOG（evdev/readusbjoy 日志出口）。
 *   与 pnp_e2e_test.c 同口径：真实实现（写 stderr），不是桩——语义就是"把日志打出来"。 */
#include <stdarg.h>
void RARCH_LOG(char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
unsigned int g_joydev_fallback_calls;   /* rkj 计数（stubs 定义） */

#include "cgm_upgrade.h"
void ReadJoystickProc(void);

static int make_pad(unsigned short vid, unsigned short pid, const char *name, int with_joydev)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { printf("!! uinput open fail errno=%d\n", errno); return -1; }
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 || ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) { close(fd); return -2; }
    {
        int i;
        for (i = 0; i < 12; i++)
            if (ioctl(fd, UI_SET_KEYBIT, BTN_SOUTH + i) < 0) { close(fd); return -2; }
        if (ioctl(fd, UI_SET_ABSBIT, ABS_X) < 0 || ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X) < 0) { close(fd); return -2; }
    }
    {
        struct uinput_setup us;
        struct uinput_abs_setup as;
        memset(&us, 0, sizeof us);
        us.id.bustype = BUS_USB; us.id.vendor = vid; us.id.product = pid; us.id.version = 0x110;
        snprintf(us.name, sizeof us.name, "%s", name);
        if (ioctl(fd, UI_DEV_SETUP, &us) < 0) { close(fd); return -3; }
        memset(&as, 0, sizeof as);
        as.code = ABS_X; as.absinfo.minimum = -32768; as.absinfo.maximum = 32767;
        if (ioctl(fd, UI_ABS_SETUP, &as) == 0) {}
        as.code = ABS_HAT0X; as.absinfo.minimum = -1; as.absinfo.maximum = 1;
        if (ioctl(fd, UI_ABS_SETUP, &as) == 0) {}
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) { close(fd); return -4; }
    (void)with_joydev;
    return fd;
}

int main(int argc, char **argv)
{
    int ufd, t;
    int ufd2 = -1;
    setbuf(stdout, NULL);
    (void)argc; (void)argv;

    printf("=== JSN TEST START ===\n");

    /* 造一台 0810:0001 version=0x110 的手柄（45 号命中 0110 表的同型设备） */
    ufd = make_pad(0x0810, 0x0001, "Twin USB Joystick", 1);
    /* ★ R550c：同帧内紧接着造第二台（45 号场景：两台同精度窗内出现，
     *   slot0 先扫并刷基线、slot1 同帧漏检）。只 poll 一次后断言 slot1 已打开第2台。 */
    ufd2 = make_pad(0x0810, 0x0001, "Twin USB Joystick", 1);
    if (ufd2 >= 0) printf("pad2 created same-instant (uinput fd=%d)\n", ufd2);
    else printf("pad2 create failed rc=%d（同帧双台条件未成立）\n", ufd2);
    if (ufd < 0) { printf("!! make_pad rc=%d\n", ufd); return 2; }
    printf("pad created (uinput fd=%d)\n", ufd);

    /* 等 jsN 节点出现（joydev 内核为 uinput 造 js0） */
    for (t = 0; t < 300; t++) { if (access("/dev/input/js0", 0) == 0) break; usleep(10000); }
    if (t >= 300) { printf("!! js0 absent\n"); ioctl(ufd, UI_DEV_DESTROY); close(ufd); return 3; }
    printf("js0 present (joydev 节点就绪)\n");

    /* ★ 直接调产品 ReadJoystickProc() —— 内部走 ReadUSBJoy(0..3)：
     *   evdev 主通道若接管则不走 jsN；本程序期望验证 jsN 兜底是否被走到。 */
    {
        unsigned int fb0 = g_joydev_fallback_calls;
        int i;
        printf("fb before=%u\n", fb0);
        for (i = 0; i < 200 && g_joydev_fallback_calls == fb0; i++) {
            ReadJoystickProc();
            usleep(5000);
        }
        printf("polls=%d fallback_calls=%u (0=evdev 接管/未触发兜底)\n",
               i, g_joydev_fallback_calls - fb0);
        printf("joy_key[0..3] = %08x %08x %08x %08x\n",
               *(unsigned int *)(joy_key + 0), *(unsigned int *)(joy_key + 4),
               *(unsigned int *)(joy_key + 8), *(unsigned int *)(joy_key + 12));
        printf("survived 200 polls — 进程存活\n");
        /* ★ R550c 断言：同帧双台 ⇒ slot0 与 slot1 应分别打开两台（devnode 非空且互异）。
         *   全局指纹基线旧实现下 slot1 漏检 ⇒ slot1_open=0 且 fallback>0（落 jsN）。 */
        {
            const char *d0 = cgm_evdev_devnode(0);
            const char *d1 = cgm_evdev_devnode(1);
            int ok = (d0[0] != 0 && d1[0] != 0 && strcmp(d0, d1) != 0);
            printf("R550c same-instant dual: slot0=%s slot1=%s -> %s\n",
                   d0[0] ? d0 : "(empty)", d1[0] ? d1 : "(empty)",
                   ok ? "PASS（两台同帧双开）" : "FAIL（slot1 漏检，45号同型）");
            if (!ok) printf("R550C_FAIL\n");
        }
    }

    /* 注入一次按键，看 jsN 路径解码是否置位 */
    {
        struct input_event ev;
        int jfd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK);
        printf("test open js0 fd=%d errno=%d\n", jfd, errno);
        if (jfd >= 0) {
            /* 排干 INIT */
            char buf[8]; int n = 0;
            while (read(jfd, buf, 8) == 8 && n++ < 64) {}
            printf("drained INIT=%d\n", n);
            close(jfd);
        }
        /* 经 uinput 发一个按键事件（evdev 与 joydev 都会收到） */
        memset(&ev, 0, sizeof ev);
        ev.type = EV_KEY; ev.code = BTN_SOUTH; ev.value = 1;
        write(ufd, &ev, sizeof ev);
        ev.type = EV_SYN; ev.code = SYN_REPORT; ev.value = 0;
        write(ufd, &ev, sizeof ev);
        {
            int i;
            for (i = 0; i < 50; i++) {
                ReadJoystickProc();
                if (*(unsigned int *)(joy_key + 0) & 0x2000) break;
                usleep(5000);
            }
            printf("after BTN_SOUTH joy_key0=0x%08x (RK_A=0x2000) fb=%u\n",
                   *(unsigned int *)(joy_key + 0), g_joydev_fallback_calls);
        }
        ev.type = EV_KEY; ev.code = BTN_SOUTH; ev.value = 0;
        write(ufd, &ev, sizeof ev);
        ev.type = EV_SYN; ev.code = SYN_REPORT; ev.value = 0;
        write(ufd, &ev, sizeof ev);
    }

    printf("=== JSN TEST SURVIVED ===\n");
    if (ufd2 >= 0) { ioctl(ufd2, UI_DEV_DESTROY); close(ufd2); }
    ioctl(ufd, UI_DEV_DESTROY);
    close(ufd);
    return 0;
}
