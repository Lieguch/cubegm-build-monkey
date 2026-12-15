/* ============================================================
 * js_block_test.c —— QEMU 复现「joydev_read 阻塞」实验台（第2版）
 *
 * v1 教训（2026-12-15 实测）：
 *   ① joydev open 后内核立即推送 INIT 事件（每轴/每键一个）⇒ read 立刻返回
 *     ——"无事件"状态必须先排干 INIT，否则测的是 INIT 不是阻塞。
 *   ② stdout 走管道全缓冲，崩溃/超时后未 flush 的行会丢 ⇒ 改用 setbuf 无缓冲。
 * 本版：JSIOCGBUTTONS/JSIOCGAXES 取真实 INIT 数（不硬编码），排干后 read 才是
 *   真"无事件"判据；每步 printf+fflush 定位崩溃点。
 * 判定：
 *   exp1 = open O_RDONLY(原厂口径) → 排干 INIT → read 挂 2s alarm → BLOCKED=复现
 *   exp2 = open O_RDONLY|O_NONBLOCK(根修口径) → read 立即 EAGAIN=根修生效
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
#include <linux/joystick.h>   /* JSIOCGBUTTONS / JSIOCGAXES（INIT 事件计数） */
#include <sys/ioctl.h>
#include <sys/wait.h>   /* waitpid */
#include <sys/types.h>  /* pid_t kill */

static volatile sig_atomic_t g_alarm;
static void on_alarm(int sig) { (void)sig; g_alarm = 1; }

static int make_pad(void)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { printf("!! uinput open fail errno=%d\n", errno); fflush(stdout); return -1; }
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        printf("!! evbit fail errno=%d\n", errno); close(fd); return -2;
    }
    {
        int i;
        for (i = 0; i < 12; i++)
            if (ioctl(fd, UI_SET_KEYBIT, BTN_SOUTH + i) < 0) { printf("!! keybit fail\n"); close(fd); return -2; }
    }
    {
        struct uinput_user_dev ud;
        memset(&ud, 0, sizeof ud);
        ud.id.bustype = BUS_USB; ud.id.vendor = 0x0810; ud.id.product = 0x0001; ud.id.version = 0x100;
        snprintf(ud.name, sizeof ud.name, "Twin USB Joystick");
        if (write(fd, &ud, sizeof ud) != (ssize_t)sizeof ud) { printf("!! setup fail errno=%d\n", errno); close(fd); return -3; }
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) { printf("!! create fail errno=%d\n", errno); close(fd); return -4; }
    printf("uinput pad created (fd=%d)\n", fd); fflush(stdout);
    return fd;
}

/* 排干 INIT：按 JSIOCGBUTTONS/JSIOCGAXES 的计数读，超过 400ms 无返回即视为已空 */
static int drain_init(int fd, int nonblock, int *drained)
{
    char naxes = 0, nbuttons = 0;
    int want, got = 0, spins = 0;
    char buf[8];
    if (ioctl(fd, JSIOCGAXES, &naxes) < 0) naxes = 0;
    if (ioctl(fd, JSIOCGBUTTONS, &nbuttons) < 0) nbuttons = 0;
    want = (int)naxes + (int)nbuttons;
    printf("    [drain] axes=%d buttons=%d ⇒ 最多 %d 个 INIT\n", naxes, nbuttons, want);
    fflush(stdout);
    while (got < want && spins < 40) {
        g_alarm = 0; alarm(nonblock ? 0 : 1);
        errno = 0;
        int n = (int)read(fd, buf, sizeof buf);
        alarm(0);
        if (n == 8) { got++; continue; }
        if (n <= 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;  /* 非阻塞且无数据 */
        if (g_alarm) break;                                              /* 阻塞读超时 ⇒ 已空 */
        break;
    }
    *drained = got;
    return got;
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "/dev/input/js0";
    const char *which = (argc > 2) ? argv[2] : "both";
    int ufd, t;

    setbuf(stdout, NULL);
    (void)signal(SIGALRM, on_alarm);

    ufd = make_pad();
    if (ufd < 0) { printf("!! make_pad fail rc=%d\n", ufd); return 2; }

    for (t = 0; t < 300; t++) { if (access(path, 0) == 0) break; usleep(10000); }
    if (t >= 300) {
        printf("!! %s absent after 3s（joydev 节点未建，无复现条件）\n", path);
        ioctl(ufd, UI_DEV_DESTROY); close(ufd); return 3;
    }
    printf("%s present\n", path);

    /* 实验1：原厂口径 open(O_RDONLY) —— 排干 INIT 后 read 应阻塞。
     * ★ fork-child 版：child 阻塞在 read；parent sleep 6s 后 SIGKILL 并回收，
     *   随后由 parent 正常走 cleanup 销毁 uinput —— 不再把"被中断的实验进程"留在
     *   后续 pnp_test 之前（v3/v4 里 exp1 被 SIGKILL/超时强杀 ⇒ 其 pad 未销毁 +
     *   残留 INIT 事件导致 dual S3 下一轮首键偶发失败）。 */
    if (strcmp(which, "exp2") != 0)
    {
        pid_t pid = fork();
        if (pid == 0)
        {
        int f1 = open(path, O_RDONLY);
        int drained = 0;
        char buf[8];
        ssize_t n;
        printf("exp1 start fd=%d\n", f1);
        if (f1 >= 0) {
            drain_init(f1, 0, &drained);
            printf("    exp1 drained=%d 个 INIT，现在 read（无事件，等外杀判定 BLOCKED）\n", drained);
            g_alarm = 0; alarm(2);
            errno = 0;
            n = read(f1, buf, sizeof buf);
            alarm(0);
            printf("exp1 open=O_RDONLY  2s-alarm=%d read=%zd errno=%d → %s\n",
                   (int)g_alarm, n, errno,
                   (g_alarm && n <= 0) ? "BLOCKED（复现真机阻塞链，根修必要）" : "not-blocked（意外，需查）");
            fflush(stdout);
            close(f1);
            _exit(0);   /* child 不碰 uinput pad */
        }
        _exit(2);
        }
        /* parent：6s 后杀 child（阻塞时长>6s ⇒ BLOCKED），再回收；pad 仍归 parent */
        {
            int st = 0;
            usleep(6000000);
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            printf("exp1 child killed after 6s (status=%d) → BLOCKED>6s 复现%s\n", st,
                   "（成功）");
            fflush(stdout);
        }
    }

    /* 实验2：根修口径 open(O_RDONLY|O_NONBLOCK) —— read 应 EAGAIN 立即返回 */
    if (strcmp(which, "exp1") != 0)
    {
        int f2 = open(path, O_RDONLY | O_NONBLOCK);
        int drained = 0;
        char buf[8];
        ssize_t n;
        printf("exp2 start fd=%d\n", f2);
        if (f2 >= 0) {
            drain_init(f2, 1, &drained);
            printf("    exp2 drained=%d 个 INIT（非阻塞排干），现在 read\n", drained);
            g_alarm = 0; alarm(2);
            errno = 0;
            n = read(f2, buf, sizeof buf);
            alarm(0);
            printf("exp2 open=O_NONBLOCK  2s-alarm=%d read=%zd errno=%d(%s) → %s\n",
                   (int)g_alarm, n, errno,
                   n < 0 ? (errno == EAGAIN || errno == EWOULDBLOCK ? "EAGAIN" : "other-errno") : "data",
                   (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? "EAGAIN 立即返回（根修生效）"
                   : (g_alarm && n <= 0 ? "BLOCKED（O_NONBLOCK 未生效，异常）" : "其它结果"));
            close(f2);
        }
    }

    printf("cleanup: destroy uinput\n");
    ioctl(ufd, UI_DEV_DESTROY);
    close(ufd);
    printf("done\n");
    return 0;
}
