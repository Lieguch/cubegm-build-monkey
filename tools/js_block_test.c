/* ============================================================
 * js_block_test.c —— QEMU 复现「joydev_read 阻塞」实验台
 *
 * 背景（2026-12-15 真机 43 号铁证链）：
 *   原厂 ReadUSBJoy 用纯 O_RDONLY(0x800，无 O_NONBLOCK) 打开里面的 /dev/input/jsN。
 *   joydev_read 在"设备存在但无事件"时阻塞（内核等待队列），真机 43 号链：
 *     拔 1拖2 → js2 存活(为 1拖1 保留的 joydev 节点)但 77s 无事件
 *     → ReadJoystickThread(15ms) 阻塞在 read(fd,8B)
 *     → XintiaoThread 心跳停 → 看门狗超时 → icube 杀 rkgame 重启 ×3。
 *   本程序在 QEMU（真实内核 + 真实 uinput + 真实 joydev）里**原样复现**：
 *     实验1: open O_RDONLY + read(8B) —— SIGALRM 2s 未返回 ⇒ BLOCKED。
 *     实验2: open O_RDONLY|O_NONBLOCK + read —— 应立即 EAGAIN。
 *   判定：实验1 BLOCKED 且 实验2 EAGAIN ⇒ 复现成功、根修（O_NONBLOCK）有依据。
 * 不连产品 .o —— 纯粹内核行为取证，避免自指。
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <linux/input.h>
#include <linux/uinput.h>   /* UI_DEV_CREATE / UI_DEV_DESTROY —— 漏此头致编译失败 */
#include <sys/ioctl.h>

static volatile sig_atomic_t g_alarm;

static void on_alarm(int sig) { (void)sig; g_alarm = 1; }

static int make_pad(void)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { printf("!! uinput open fail errno=%d\n", errno); return -1; }
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 || ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) { close(fd); return -2; }
    {
        int i;
        for (i = 0; i <= 11; i++) if (ioctl(fd, UI_SET_KEYBIT, BTN_SOUTH + i) < 0) { close(fd); return -2; }
    }
    {
        struct uinput_user_dev ud;
        memset(&ud, 0, sizeof ud);
        ud.id.bustype = BUS_USB; ud.id.vendor = 0x0810; ud.id.product = 0x0001; ud.id.version = 0x100;
        snprintf(ud.name, sizeof ud.name, "Twin USB Joystick");
        if (write(fd, &ud, sizeof ud) != (ssize_t)sizeof ud) { close(fd); return -3; }
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) { close(fd); return -4; }
    return fd;
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "/dev/input/js0";
    int ufd, t;

    (void)signal(SIGALRM, on_alarm);

    ufd = make_pad();
    if (ufd < 0) { printf("!! make_pad fail rc=%d\n", ufd); return 2; }
    printf("uinput pad created (fd=%d)\n", ufd);

    for (t = 0; t < 300; t++) { if (access(path, 0) == 0) break; usleep(10000); }
    if (t >= 300) { printf("!! %s absent after 3s → joyful dev 不在（无复现条件）\n", path);
                    ioctl(ufd, UI_DEV_DESTROY); close(ufd); return 3; }
    printf("%s present (joydev 节点已由内核为 uinput 设备建立)\n", path);

    /* 实验1：原厂口径 open(O_RDONLY) + read —— 无事件输入时是否阻塞 */
    {
        int f1 = open(path, O_RDONLY);
        char buf[8];
        ssize_t n;
        if (f1 < 0) { printf("!! exp1 open fail errno=%d\n", errno); }
        g_alarm = 0; alarm(2);
        errno = 0;
        n = read(f1, buf, sizeof buf);
        alarm(0);
        printf("exp1 open=O_RDONLY fd=%d 2s-alarm=%d read=%zd errno=%d → %s\n",
               f1, (int)g_alarm, n, errno,
               (g_alarm && n <= 0) ? "BLOCKED（复现真机阻塞，根修必要）" : "not-blocked（结果意外）");
        {
            /* 被 SIGALRM 打断后 fd 状态不定，直接 close 即可 */
        }
        close(f1);
    }

    /* 实验2：根修口径 open(O_RDONLY|O_NONBLOCK) + read —— 应立即 EAGAIN */
    {
        int f2 = open(path, O_RDONLY | O_NONBLOCK);
        char buf[8];
        ssize_t n;
        if (f2 < 0) { printf("!! exp2 open fail errno=%d\n", errno); }
        errno = 0;
        g_alarm = 0; alarm(2);
        n = read(f2, buf, sizeof buf);
        alarm(0);
        printf("exp2 open=O_RDONLY|O_NONBLOCK fd=%d 2s-alarm=%d read=%zd errno=%d(%s) → %s\n",
               f2, (int)g_alarm, n, errno,
               n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? "EAGAIN 立即返回（根修生效）"
               : (n <= 0 && g_alarm ? "BLOCKED（O_NONBLOCK 未生效，异常）" : "其它结果"));
        close(f2);
    }

    ioctl(ufd, UI_DEV_DESTROY);
    close(ufd);
    printf("done\n");
    return 0;
}
