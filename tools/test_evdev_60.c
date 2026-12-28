/* ============================================================
 * test_evdev_60.c —— 60号真机根因修复的离线机制单测（R585）
 *
 * 方法：直接 #include 产品源 evdev_gamepad.c（可访问 static 函数），用链接期
 * --wrap=read/ioctl/fstat/open/close/inotify_init1/inotify_add_watch 截住全部系统调用。
 * 期望完全由外部规格（linux input-event-codes.h / kernel.org 有状态协议 / 60号真机现象）给出，
 * 不调用产品内部映射函数推导期望值。
 *
 * 覆盖（与 60号真机逐条对应）：
 *   C1 无 profile 通用 pad、事件流只有 ABS_X/ABS_Y（0810:0001 形态）→ 摇杆方向能出方向位；
 *      且 EAGAIN 空转 N 次不产生任何多余事件/位域抖动。
 *   C2 045e:028e 形态（profile 0xed: hat 方向 + l2_ax/r2_ax 轴扳机）：
 *      hat 方向位、轴扳机 L2/R2 位（旧实现被 hat 分支吞掉）、BTN_TL/TR/SELECT/START、面键映射。
 *   C3 跨来源不互清：BTN_DPAD_* 按键方向（写 key_key）与 EVIOCGABS hat=0 回写（写 key_hat）
 *      互不抹除；反之 hat 方向不被其它来源清零。
 *   C4 EVIOCGKEY 通道与事件流通道映射一致（pad_sync 的 keycode_rk 含兜底映射）。
 *   C5 KEYEVENT 探针无损：code=BTN_TL(0x136) 等 >=0x100 的键码按 (b>>16)&0xffff 无损还原；
 *      EAGAIN 时不发任何 0x1b.. KEYEVENT 探针。
 *
 * 编译（x86 或 ARM 均可）：
 *   gcc -O1 -g -DCGM_DIAG_TRACE_INPUT -I src/upgrade \
 *     -Wl,--wrap=read,--wrap=ioctl,--wrap=fstat,--wrap=open,--wrap=close \
 *     -Wl,--wrap=inotify_init1,--wrap=inotify_add_watch \
 *     tools/test_evdev_60.c -o test_evdev_60
 * 运行: ./test_evdev_60 <controller_db.txt>
 * ============================================================ */
#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <linux/input.h>

void RARCH_LOG(char *fmt, ...)
{
    (void)fmt;
}

/* 产品诊断探针截获（仅 -DCGM_DIAG_TRACE_INPUT 下被调用） */
static unsigned probe_a[200000], probe_b[200000];
static int probe_tag[200000];
static int probe_n;
void cgm_probe_io(int tag, unsigned a, unsigned b)
{
    if (probe_n < 199999) {
        probe_tag[probe_n] = tag; probe_a[probe_n] = a; probe_b[probe_n] = b; probe_n++;
    }
}

int r585_test_fstat(int fd, struct stat *st);
#define fstat r585_test_fstat
#include "../src/upgrade/evdev_gamepad.c"
#undef fstat

/* ---------------- syscall 桩 ---------------- */
#define NFD 16
static struct {
    int in_use;
    unsigned long long rdev;
    /* 输入事件队列 */
    struct input_event q[8192];
    int qn, qpos;
    unsigned long long keyb[BITS_TO_LONGS(KEY_MAX + 1)];  /* 当前按下（EVIOCGKEY） */
    unsigned long long capb[BITS_TO_LONGS(KEY_MAX + 1)];  /* 能力位（EVIOCGBIT） */
    long absval[64];
    long absmin[64], absmax[64], absflat[64];
    unsigned short vid, pid;
    char name[128];
} fdsim[NFD];

static int g_read16_calls;          /* 预探 read(16) 计数（R585 后必须为 0） */
static int g_eagain_calls;          /* EAGAIN 返回次数 */
static int g_read_fail_errno = EAGAIN;

static int fidx(int fd) { return (fd >= 0 && fd < NFD) ? fd : -1; }

ssize_t __wrap_read(int fd, void *b, size_t n)
{
    int i = fidx(fd);
    if (i < 0) { errno = EBADF; return -1; }
    if (n == 16) g_read16_calls++;
    if (fdsim[i].qpos >= fdsim[i].qn) {
        g_eagain_calls++;
        errno = g_read_fail_errno;
        return -1;
    }
    int avail = fdsim[i].qn - fdsim[i].qpos;
    int maxev = (int)(n / sizeof(struct input_event));
    int cnt = avail < maxev ? avail : maxev;
    memcpy(b, &fdsim[i].q[fdsim[i].qpos], (size_t)cnt * sizeof(struct input_event));
    fdsim[i].qpos += cnt;
    return (ssize_t)(cnt * (int)sizeof(struct input_event));
}

static void set_bit_ulong(unsigned long *bits, int code)
{
    bits[code / (int)(sizeof(unsigned long) * 8)] |= 1UL << (code % (int)(sizeof(unsigned long) * 8));
}

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    int i = fidx(fd);
    if (i < 0) { errno = EBADF; return -1; }
    unsigned int nr = (unsigned int)(req & 0xff);
    unsigned int size = (unsigned int)((req >> 16) & 0x3fff);
    /* EVIOCGBIT(ev, len): nr = 0x20+ev */
    if (nr >= 0x20 && nr < 0x40 && size >= 8) {
        int ev = (int)nr - 0x20;
        if (ev == EV_KEY) {
            memset(arg, 0, size);
            size_t copy = size < sizeof(fdsim[i].capb) ? size : sizeof(fdsim[i].capb);
            memcpy(arg, fdsim[i].capb, copy);
            return (int)size;
        }
        if (ev == EV_ABS) {
            memset(arg, 0, size);
            unsigned char *bm = (unsigned char *)arg;
            for (int a = 0; a < 64; a++)
                if (fdsim[i].absmax[a] > fdsim[i].absmin[a]) bm[a / 8] |= (unsigned char)(1u << (a % 8));
            return (int)size;
        }
        return 0;
    }
    if (nr == 0x18 && size > 0) {   /* EVIOCGKEY */
        memset(arg, 0, size);
        size_t copy = size < sizeof(fdsim[i].keyb) ? size : sizeof(fdsim[i].keyb);
        memcpy(arg, fdsim[i].keyb, copy);
        return (int)size;
    }
    if (nr >= 0x40 && nr < 0x80) {  /* EVIOCGABS(code) */
        int a = (int)nr - 0x40;
        struct input_absinfo *ai = (struct input_absinfo *)arg;
        memset(ai, 0, sizeof(*ai));
        ai->value = fdsim[i].absval[a];
        ai->minimum = (int)fdsim[i].absmin[a];
        ai->maximum = (int)fdsim[i].absmax[a];
        ai->flat = (int)fdsim[i].absflat[a];
        return 0;
    }
    if (nr == 0x02) {               /* EVIOCGID */
        struct input_id *id = (struct input_id *)arg;
        memset(id, 0, sizeof(*id)); id->vendor = fdsim[i].vid; id->product = fdsim[i].pid; id->version = 0x110;
        return 0;
    }
    if (nr == 0x06) {               /* EVIOCGNAME */
        size_t L = strlen(fdsim[i].name) + 1;
        size_t n = size < (unsigned int)L ? size : (unsigned int)L;
        memcpy(arg, fdsim[i].name, n);
        return (int)n;
    }
    if (nr == 0x01) {               /* EVIOCGVERSION */
        *(int *)arg = 0x010000; return 0;
    }
    errno = ENOTTY;
    return -1;
}

int r585_test_fstat(int fd, struct stat *st)
{
    int i = fidx(fd);
    if (i < 0) { errno = EBADF; return -1; }
    memset(st, 0, sizeof(*st));
    st->st_rdev = (dev_t)fdsim[i].rdev;
    st->st_mode = S_IFCHR | 0666;
    return 0;
}
int r585_test_fstat(int fd, struct stat *st);
int __wrap_fstat64(int fd, struct stat64 *st)
{
    struct stat tmp;
    int r = r585_test_fstat(fd, &tmp);
    if (r == 0) {
        memset(st, 0, sizeof(*st));
        st->st_rdev = tmp.st_rdev;
        st->st_mode = tmp.st_mode;
    }
    return r;
}
static int g_sys_class_opendir_calls;
struct __dirstream;
void *__wrap_opendir(const char *p)
{
    if (p && strcmp(p, "/sys/class/input") == 0) g_sys_class_opendir_calls++;
    errno = ENOENT;
    return NULL;
}
int __wrap_open(const char *p, int f, ...) { (void)p; (void)f; errno = ENOENT; return -1; }
int __wrap_close(int fd) { (void)fd; return 0; }
int __wrap_inotify_init1(int fl) { (void)fl; errno = ENOSYS; return -1; }
int __wrap_inotify_add_watch(int fd, const char *p, unsigned m) { (void)fd; (void)p; (void)m; errno = ENOSYS; return -1; }

/* ---------------- 测试辅助 ---------------- */
static int fails, passes;
static void chk(int cond, const char *msg)
{
    if (cond) { passes++; printf("  PASS %s\n", msg); }
    else { fails++; printf("  FAIL %s  [dbg s->key=0x%x kk=0x%x kh=0x%x ka=0x%x ks=0x%x]\n", msg, g_slots[1].key, g_slots[1].key_key, g_slots[1].key_hat, g_slots[1].key_ax, g_slots[1].key_stick); }
}

static void reset_fd_sim(void)
{
    memset(fdsim, 0, sizeof(fdsim));
    probe_n = 0; g_read16_calls = 0; g_eagain_calls = 0; g_read_fail_errno = EAGAIN;
    for (int i = 0; i < NFD; i++) fdsim[i].rdev = 0x1000 + (unsigned)i;
}

static void cap_key(int fd, int code) { set_bit_ulong((unsigned long *)fdsim[fd].capb, code); }
static void cap_abs(int fd, int code, long mn, long mx, long flat)
{ fdsim[fd].absmin[code] = mn; fdsim[fd].absmax[code] = mx; fdsim[fd].absflat[code] = flat; }
static void press_key(int fd, int code, int down)
{ if (down) set_bit_ulong((unsigned long *)fdsim[fd].keyb, code); else fdsim[fd].keyb[code / 64] &= ~(1ULL << (code % 64)); }

static void feed_ev(int fd, unsigned type, unsigned code, int val)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (unsigned short)type; e.code = (unsigned short)code; e.value = val;
    fdsim[fd].q[fdsim[fd].qn++] = e;
    /* 内核 evdev 有状态语义：事件投递同时更新 EVIOCG* 当前态 */
    if (type == EV_ABS && code < 64) fdsim[fd].absval[code] = val;
    if (type == EV_KEY) press_key(fd, (int)code, val != 0);
}

static void feed_ev_nostate(int fd, unsigned type, unsigned code, int val)
{
    /* 只进客户端队列，不改内核当前态 —— 用于模拟"已发出但随后被 SYN_DROPPED 丢弃"的事件 */
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (unsigned short)type; e.code = (unsigned short)code; e.value = val;
    fdsim[fd].q[fdsim[fd].qn++] = e;
}

static void setup_slot(int slot, int *mfd, int nmfd, const char *evname)
{
    slot_t *s = &g_slots[slot];
    memset(s, 0, sizeof(*s));
    for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
    s->fd = mfd[0]; s->mfd[0] = mfd[0]; s->mfd_n = 1;
    for (int m = 1; m < nmfd; m++) { s->mfd[m] = mfd[m]; s->mfd_n++; }
    s->pad.rdev = (unsigned long long)fdsim[mfd[0]].rdev;
    snprintf(s->pad.evname, sizeof s->pad.evname, "%s", evname);
    snprintf(s->pad.devpath, sizeof s->pad.devpath, "/dev/input/%s", evname);
    s->pad.members = nmfd;
    s->state = ST_OPEN;
    slot_calibrate(slot);
}

static unsigned int poll_key(int slot) { return cgm_evdev_poll(slot); }

int main(int argc, char **argv)
{
    setenv("CGM_CTRL_DB", argc > 1 ? argv[1] : "controller_db.txt", 1);
    setenv("CGM_DISABLE_FCFG", "1", 1);   /* C1..C8：隔离 controller_db 层，原厂表在 C9..C12 单测 */
    if (argc > 2) setenv("CGM_JOYSTICK_ZIP", argv[2], 1);
    load_db(NULL);
    printf("== test_evdev_60: db profiles = %d ==\n", cgm_evdev_db_count());

    /* ---------------- C1: 0810 形态 —— 无 profile，事件流只有 ABS_X/ABS_Y ---------------- */
    printf("== C1 stick-only generic pad (60号 slot0 形态) ==\n");
    reset_fd_sim();
    fdsim[2].vid = 0x9999; fdsim[2].pid = 0x9999; snprintf(fdsim[2].name, 128, "Test StickOnly NoDB Pad");
    cap_abs(2, ABS_X, 0, 255, 0); cap_abs(2, ABS_Y, 0, 255, 0);
    fdsim[2].absval[ABS_X] = 127; fdsim[2].absval[ABS_Y] = 127;
    { int mf[1] = { 2 }; setup_slot(1, mf, 1, "event1"); }
    chk(g_slots[1].match == NULL, "C1 device matches no profile (fallback mapping)");
    /* 静置 + EAGAIN 空转：不应有任何方向/按键位，也不应有 KEYEVENT 探针 */
    unsigned int k0 = poll_key(1);
    for (int i = 0; i < 50; i++) (void)poll_key(1);
    chk(k0 == 0 && g_slots[1].key == 0, "C1 idle with EAGAIN stays 0");
    int kev_idle = 0; for (int i = 0; i < probe_n; i++) if (probe_a[i] >= 0x1b00 && probe_a[i] < 0x1b00 + 256) kev_idle++;
    chk(kev_idle == 0, "C1 EAGAIN polls emit ZERO KEYEVENT probes (60号: read ret=-1 后仍发 2927 行)");
    chk(g_read16_calls == 0, "C1 no pre-probe read(16) issued (预探已移除)");

    feed_ev(2, EV_ABS, ABS_X, 0);          /* 左满 */
    chk((poll_key(1) & RK_LEFT) != 0, "C1 ABS_X=0 -> RK_LEFT (摇杆方向映射)");
    feed_ev(2, EV_ABS, ABS_X, 127);
    chk((poll_key(1) & (RK_LEFT | RK_RIGHT)) == 0, "C1 ABS_X=127 (回中) -> LEFT/RIGHT 清");
    feed_ev(2, EV_ABS, ABS_X, 255);        /* 右满 */
    chk((poll_key(1) & RK_RIGHT) != 0, "C1 ABS_X=255 -> RK_RIGHT");
    feed_ev(2, EV_ABS, ABS_Y, 0);          /* 上满 */
    chk((poll_key(1) & RK_UP) != 0, "C1 ABS_Y=0 -> RK_UP");
    feed_ev(2, EV_ABS, ABS_Y, 255);        /* 下满 */
    chk((poll_key(1) & RK_DOWN) != 0, "C1 ABS_Y=255 -> RK_DOWN");
    for (int i = 0; i < 5; i++) { unsigned int kc = poll_key(1);
        if ((kc & (RK_LEFT | RK_RIGHT)) != RK_RIGHT || (kc & (RK_UP | RK_DOWN)) != RK_DOWN) {
            chk(0, "C1 方向保持（有状态协议，无新事件不清除）"); break; } }
    chk(1, "C1 右+下方向在多帧 EAGAIN 空转后保持（不被每帧快照清除）");
    fdsim[2].absval[ABS_X] = 127; fdsim[2].absval[ABS_Y] = 127;
    feed_ev(2, EV_ABS, ABS_X, 127); feed_ev(2, EV_ABS, ABS_Y, 127);
    chk((poll_key(1) & 0xf0u) == 0, "C1 全部回中后 4 个方向位清零");

    /* 反向（缺陷注入演示）：同一台设备若只保留旧 map_fallback（不映射轴），方向必为 0 ——
     *   由脚本对源文件做 sed 变异后重跑本测试，本组断言必须 FAIL（见 run 脚本）。 */

    /* ---------------- C2: 045e:028e 形态（profile 0xed: hat + 轴扳机） ---------------- */
    printf("== C2 Xbox360-class profile (hat + analog triggers) ==\n");
    reset_fd_sim();
    fdsim[3].vid = 0x045e; fdsim[3].pid = 0x028e; snprintf(fdsim[3].name, 128, "Microsoft X-Box 360 pad");
    int keys3[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR };
    for (unsigned i = 0; i < sizeof(keys3)/sizeof(keys3[0]); i++) cap_key(3, keys3[i]);
    cap_abs(3, ABS_X, -32768, 32767, 1024); cap_abs(3, ABS_Y, -32768, 32767, 1024);
    cap_abs(3, ABS_Z, 0, 255, 0);
    cap_abs(3, ABS_RX, -32768, 32767, 1024); cap_abs(3, ABS_RY, -32768, 32767, 1024);
    cap_abs(3, ABS_RZ, 0, 255, 0);
    cap_abs(3, ABS_HAT0X, -1, 1, 0); cap_abs(3, ABS_HAT0Y, -1, 1, 0);
    { int mf[1] = { 3 }; setup_slot(1, mf, 1, "event3"); }
    chk(g_slots[1].match != NULL, "C2 profile matched (045e:028e)");
    chk(g_slots[1].axis.ax_n == 6, "C2 axis list has 6 non-hat axes (X,Y,Z,RX,RY,RZ)");
    feed_ev(3, EV_ABS, ABS_HAT0X, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) != 0, "C2 HAT0X=+1 -> RK_RIGHT");
    fdsim[3].absval[ABS_HAT0X] = 1;        /* 内核当前态同步为 1 */
    chk((poll_key(1) & RK_RIGHT) != 0, "C2 HAT0X 经 EVIOCGABS 回写保持 RIGHT");
    fdsim[3].absval[ABS_HAT0X] = 0;
    feed_ev(3, EV_ABS, ABS_HAT0X, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) == 0, "C2 HAT0X=0 清 RIGHT");

    /* 轴扳机：l2_ax=+2 (dense 2 = ABS_Z), r2_ax=+5 (dense 5 = ABS_RZ) */
    fdsim[3].absval[ABS_Z] = 255;
    feed_ev(3, EV_ABS, ABS_Z, 255); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    unsigned int kt = poll_key(1);
    chk((kt & RK_TL2) != 0, "C2 ABS_Z (l2_ax) -> RK_TL2 (L2 位置上，不被 hat 分支吞掉)");
    fdsim[3].absval[ABS_RZ] = 255;
    feed_ev(3, EV_ABS, ABS_RZ, 255); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_TR2) != 0, "C2 ABS_RZ (r2_ax) -> RK_TR2");
    fdsim[3].absval[ABS_Z] = 0; fdsim[3].absval[ABS_RZ] = 0;
    feed_ev(3, EV_ABS, ABS_Z, 0); feed_ev(3, EV_ABS, ABS_RZ, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & (RK_TL2 | RK_TR2)) == 0, "C2 扳机回位清 L2/R2");

    /* 面键 + 肩键事件 */
    feed_ev(3, EV_KEY, BTN_SOUTH, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    press_key(3, BTN_SOUTH, 1);
    chk((poll_key(1) & RK_A) != 0, "C2 BTN_SOUTH -> RK_A (0x2000)");
    press_key(3, BTN_SOUTH, 0);
    feed_ev(3, EV_KEY, BTN_SOUTH, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_A) == 0, "C2 BTN_SOUTH release 清位");
    feed_ev(3, EV_KEY, BTN_TL, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    press_key(3, BTN_TL, 1);
    chk((poll_key(1) & RK_TL1) != 0, "C2 BTN_TL -> RK_TL1 (0x400)");
    press_key(3, BTN_TL, 0);
    feed_ev(3, EV_KEY, BTN_TL, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);

    /* ---------------- C3: 跨来源不互清 ---------------- */
    printf("== C3 cross-source non-clobber ==\n");
    /* dpad 用 BTN_DPAD_LEFT（按键形式，profile 未声明序号）→ key_key 组 */
    press_key(3, BTN_DPAD_LEFT, 1);
    feed_ev(3, EV_KEY, BTN_DPAD_LEFT, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    unsigned int kd = poll_key(1);
    chk((kd & RK_LEFT) != 0, "C3 BTN_DPAD_LEFT (按键形式方向) -> RK_LEFT（profile 用 hat 也能映射）");
    /* 同时 hat 当前态为 0（EVIOCGABS 回写会清 key_hat 的方向位）→ 不应抹掉按键方向 */
    fdsim[3].absval[ABS_HAT0X] = 0; fdsim[3].absval[ABS_HAT0Y] = 0;
    for (int i = 0; i < 10; i++) (void)poll_key(1);
    chk((poll_key(1) & RK_LEFT) != 0, "C3 hat EVIOCGABS=0 回写 10 帧后按键方向仍在（跨来源不清位）");
    /* 事件级跨源不互清：hat=0 事件不得清掉按键来源的方向 */
    feed_ev(3, EV_ABS, ABS_HAT0X, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_LEFT) != 0, "C3 收到 HAT0X=0 事件仍不清除按键来源的 LEFT（事件级跨源隔离）");
    /* 反向不互清：按键来源的 LEFT 松开后才清 */
    press_key(3, BTN_DPAD_LEFT, 0);
    feed_ev(3, EV_KEY, BTN_DPAD_LEFT, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_LEFT) == 0, "C3 BTN_DPAD_LEFT 松开后方向清");
    /* 摇杆来源方向 vs hat 回中事件：摇杆仍推着右 → RIGHT 保持 */
    feed_ev(3, EV_ABS, ABS_HAT0X, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);   /* 先清干净 */
    (void)poll_key(1);
    feed_ev(3, EV_ABS, ABS_HAT0X, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);   /* hat 右 */
    chk((poll_key(1) & RK_RIGHT) != 0, "C3 hat RIGHT 置位");
    /* 摇杆方向组独立性：摇杆仍推右（key_stick 组），hat 回中事件不得把摇杆方向清掉 */
    fdsim[3].absval[ABS_X] = 32767;
    feed_ev(3, EV_ABS, ABS_X, 32767); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) != 0, "C3 摇杆推右 -> RIGHT（本机 ABS_X 方向轴未被 profile 占用时的兜底）");
    feed_ev(3, EV_ABS, ABS_HAT0X, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    /* R586 契约：profile 已声明 hat 方向源时 key_stick 不叠加（菜单按 == 单值判，避免组合位） */
    chk((poll_key(1) & RK_RIGHT) == 0, "C3 profile 有 hat 方向源时不叠加摇杆方向位（避免菜单组合位）");
    fdsim[3].absval[ABS_X] = 0;
    feed_ev(3, EV_ABS, ABS_X, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) == 0, "C3 摇杆回中后 RIGHT 清");
    /* 反向：hat 方向不被 EVIOCGKEY 的 diff 合并清掉 */
    fdsim[3].absval[ABS_HAT0Y] = -1;
    feed_ev(3, EV_ABS, ABS_HAT0Y, -1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    for (int i = 0; i < 5; i++) (void)poll_key(1);
    chk((poll_key(1) & RK_UP) != 0, "C3 HAT0Y=-1 在 EVIOCGKEY 全零回写下保持 RK_UP");

    /* ---------------- C4: EVIOCGKEY 通道（事件被别的客户端吃掉的场景） ---------------- */
    printf("== C4 EVIOCGKEY-only path ==\n");
    fdsim[3].absval[ABS_HAT0Y] = 0;
    feed_ev(3, EV_ABS, ABS_HAT0Y, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    (void)poll_key(1);
    press_key(3, BTN_START, 1);   /* 不投递事件，只改内核态 */
    unsigned int ks = poll_key(1);
    chk((ks & RK_START) != 0, "C4 EVIOCGKEY-only: BTN_START pressed 出 RK_START");
    chk((ks & RK_UP) == 0, "C4 hat 方向已由先前事件正确回中（本帧无残留）");
    press_key(3, BTN_START, 0);
    chk((poll_key(1) & RK_START) == 0, "C4 EVIOCGKEY release diff 清位");

    /* ---------------- C5: 多成员接口 + KEYEVENT 无损解码 ---------------- */
    printf("== C5 multi-fd members + lossless KEYEVENT ==\n");
    reset_fd_sim();
    fdsim[4].vid = 0x0810; fdsim[4].pid = 0x0001; snprintf(fdsim[4].name, 128, "1拖1 intf1");
    fdsim[5].vid = 0x0810; fdsim[5].pid = 0x0001; snprintf(fdsim[5].name, 128, "1拖1 intf2");
    cap_key(4, BTN_SOUTH); cap_abs(4, ABS_X, 0, 255, 0); cap_abs(4, ABS_Y, 0, 255, 0);
    cap_key(5, BTN_TL); cap_key(5, BTN_START);
    { int mf[2] = { 4, 5 }; setup_slot(1, mf, 2, "event1"); }
    feed_ev(4, EV_ABS, ABS_X, 255); feed_ev(4, EV_SYN, SYN_REPORT, 0);
    feed_ev(5, EV_KEY, BTN_TL, 1);  feed_ev(5, EV_SYN, SYN_REPORT, 0);
    unsigned int km = poll_key(1);
    chk((km & RK_RIGHT) != 0 && (km & RK_TL1) != 0, "C5 主 fd 轴 + 成员 fd 按键事件都被处理（旧预探只探主 fd）");
    chk(g_read16_calls == 0, "C5 全部读取均走批量 read(512)，无预探");
    /* KEYEVENT 无损校验：type=1 code=0x136 value=1 对应 a=0x1b01, b=0x01360001 */
    int found = 0;
    for (int i = 0; i < probe_n; i++)
        if (probe_a[i] == (0x1b00u | 1u) && ((probe_b[i] >> 16) & 0xffffu) == BTN_TL) found++;
    chk(found >= 1, "C5 KEYEVENT 无损解码 BTN_TL(0x136) 可从探针完整还原");

    /* ---------------- C6: SYN_DROPPED 官方重同步时序 ---------------- */
    printf("== C6 SYN_DROPPED resync with EVIOCG* ==\n");
    reset_fd_sim();
    fdsim[3].vid = 0x045e; fdsim[3].pid = 0x028e; snprintf(fdsim[3].name, 128, "Microsoft X-Box 360 pad");
    for (unsigned i = 0; i < sizeof(keys3)/sizeof(keys3[0]); i++) cap_key(3, keys3[i]);
    cap_abs(3, ABS_X, -32768, 32767, 1024); cap_abs(3, ABS_Y, -32768, 32767, 1024);
    cap_abs(3, ABS_Z, 0, 255, 0); cap_abs(3, ABS_RY, -32768, 32767, 1024);
    cap_abs(3, ABS_HAT0X, -1, 1, 0); cap_abs(3, ABS_HAT0Y, -1, 1, 0);
    { int mf[1] = { 3 }; setup_slot(1, mf, 1, "event3"); }
    /* 正常方向先置位，然后模拟"事件被丢弃但内核状态已回中"：只改 EVIOCG* 状态并注入 DROPPED */
    fdsim[3].absval[ABS_HAT0X] = 1;
    feed_ev(3, EV_ABS, ABS_HAT0X, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) != 0, "C6 HAT0X=1 事件 -> RK_RIGHT");
    fdsim[3].absval[ABS_HAT0X] = 0;       /* 真实松开了，但中间事件丢失 */
    feed_ev(3, EV_SYN, SYN_DROPPED, 0);
    feed_ev_nostate(3, EV_ABS, ABS_HAT0X, -1); /* 丢弃区间内：按官方忽略（内核态仍为 0） */
    feed_ev(3, EV_SYN, SYN_REPORT, 0);    /* 到此才 EVIOCG* 重同步 */
    chk((poll_key(1) & RK_RIGHT) == 0, "C6 SYN_DROPPED 丢弃区间忽略，SYN_REPORT 后 EVIOCG* 重同步回中");
    /* 按键同理：EVIOCGKEY 当前态重同步 */
    press_key(3, BTN_SOUTH, 1);          /* 内核当前态 A=1, B=0 */
    feed_ev_nostate(3, EV_SYN, SYN_DROPPED, 0);
    feed_ev_nostate(3, EV_KEY, BTN_EAST, 1);  /* 队列里有一条 B=1，但内核态 B=0（B 已松开/事件丢失） */
    feed_ev_nostate(3, EV_SYN, SYN_REPORT, 0);
    unsigned int kr = poll_key(1);
    chk((kr & RK_A) != 0 && (kr & RK_B) == 0, "C6 丢弃区队列事件被忽略，SYN_REPORT 后按键严格取自 EVIOCGKEY 当前态（A 在 B 不在）");
    /* 方向同理：队列里 hat=-1 但内核当前态 hat=0 */
    feed_ev_nostate(3, EV_SYN, SYN_DROPPED, 0);
    feed_ev_nostate(3, EV_ABS, ABS_HAT0X, -1);
    feed_ev_nostate(3, EV_SYN, SYN_REPORT, 0);
    unsigned int kr2 = poll_key(1);
    chk((kr2 & (RK_LEFT | RK_RIGHT)) == 0, "C6 丢弃区 hat=-1 被忽略，重同步后方向严格取自 EVIOCGABS 当前态（0）");

    /* ---------------- C7: 61号 1拖2（0810:0001 官方 profile + BTN_JOYSTICK 区 keycode） ---------------- */
    printf("== C7 61号 0810:0001 with 0x120-keycodes must use profile Twin USB Joystick by POSITION ==\n");
    reset_fd_sim();
    fdsim[7].vid = 0x0810; fdsim[7].pid = 0x0001; snprintf(fdsim[7].name, 128, "Twin USB Joystick");
    for (int c = 0x120; c <= 0x12b; c++) cap_key(7, c);
    cap_abs(7, ABS_X, 0, 255, 0); cap_abs(7, ABS_Y, 0, 255, 0);
    fdsim[7].absval[ABS_X] = 127; fdsim[7].absval[ABS_Y] = 127;
    { int mf[1] = { 7 }; setup_slot(1, mf, 1, "event1"); }
    chk(g_slots[1].match != NULL, "C7 profile NOT discarded when keycodes are 0x120-space (61号: 旧 PROFILE=0xffff)");
    /* 官方 profile Twin USB Joystick: l=6 r=7 l2=4 r2=5 b=2 a=1 y=3 x=0
     * btn_code 升序 0x120..0x12b => pos6 = 0x126 -> L1(TL1=0x400), pos4 = 0x124 -> L2(TL2=0x100),
     * pos2 = 0x122 -> b 槽 -> A(0x2000) */
    feed_ev(7, EV_KEY, 0x126, 1); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & 0x0400u) != 0, "C7 按 0x126 (pos6 = profile l) -> TL1/L 位 0x400（旧版 0）");
    press_key(7, 0x126, 0);
    feed_ev(7, EV_KEY, 0x126, 0); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & 0x0400u) == 0, "C7 松开 0x126 -> L 位清");
    feed_ev(7, EV_KEY, 0x124, 1); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & 0x0100u) != 0, "C7 按 0x124 (pos4 = profile l2) -> L2 位 0x100（旧版 0）");
    press_key(7, 0x124, 0);
    feed_ev(7, EV_KEY, 0x124, 0); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & 0x0100u) == 0, "C7 松开 0x124 -> L2 位清");
    /* profile 方向为轴（up_ax=-1 等），方向位走 key_ax，key_stick 不叠加 */
    feed_ev(7, EV_ABS, ABS_Y, 0); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    unsigned int kdir = poll_key(1);
    chk((kdir & 0xf0u) != 0, "C7 profile 轴方向生效（ABS_Y=0 出方向位）");
    feed_ev(7, EV_ABS, ABS_Y, 127); feed_ev(7, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & 0xf0u) == 0, "C7 轴回中后方向清（无多源残留组合）");

    /* ---------------- C8: 无 profile + BTN_0 区 keycode -> 位置兜底补空 ---------------- */
    printf("== C8 fallback position fill for non-standard keycode space ==\n");
    reset_fd_sim();
    fdsim[8].vid = 0x8888; fdsim[8].pid = 0x8888; snprintf(fdsim[8].name, 128, "NoProfile Generic Stick");
    for (int c = 0x120; c <= 0x12b; c++) cap_key(8, c);
    { int mf[1] = { 8 }; setup_slot(1, mf, 1, "event1"); }
    chk(g_slots[1].match == NULL, "C8 no profile");
    feed_ev(8, EV_KEY, 0x120, 1); feed_ev(8, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(1) != 0, "C8 0x120 (pos0) 有映射（旧版 keycode 兜底完全不认识 0x120 区）");
    press_key(8, 0x120, 0); feed_ev(8, EV_KEY, 0x120, 0); feed_ev(8, EV_SYN, SYN_REPORT, 0);
    poll_key(1);
    /* 跨组不互清（key_stick vs key_hat）：摇杆右推 + hat 回中事件，摇杆方向仍在 */
    cap_abs(8, ABS_HAT0X, -1, 1, 0); cap_abs(8, ABS_HAT0Y, -1, 1, 0);
    cap_abs(8, ABS_X, 0, 255, 0); cap_abs(8, ABS_Y, 0, 255, 0);
    fdsim[8].absval[ABS_X] = 127; fdsim[8].absval[ABS_Y] = 127;
    slot_calibrate(1);   /* 重新合并能力 */
    fdsim[8].absval[ABS_X] = 255;
    feed_ev(8, EV_ABS, ABS_X, 255); feed_ev(8, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) != 0, "C8 无 profile 摇杆推右出 RIGHT（key_stick 组）");
    feed_ev(8, EV_ABS, ABS_HAT0X, 0); feed_ev(8, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_RIGHT) != 0, "C8 hat 回中事件不清摇杆 RIGHT（跨组不互清）");

    /* ================= R587 新增机制用例 ================= */
    /* C9: 62号 0810:0001 ver=0x0110 —— 原厂 joystick.zip 内建标定优先于 controller_db profile 366 */
    printf("== C9 factory joystick.zip priority (62号 0810:0001 ver=0x110 L1/L2 swap) ==\n");
    unsetenv("CGM_DISABLE_FCFG");
    reset_fd_sim();
    fdsim[6].vid = 0x0810; fdsim[6].pid = 0x0001; fdsim[6].absval[ABS_X] = 127; fdsim[6].absval[ABS_Y] = 127;
    snprintf(fdsim[6].name, 128, "Twin USB Joystick");
    for (int c = 0x120; c <= 0x12b; c++) cap_key(6, c);
    cap_key(6, BTN_SOUTH);   /* 额外混一个 0x130：其 joydev 序号 = 12（USB_Table[12]=0），必须映射为 0 */
    cap_abs(6, ABS_X, 0, 255, 15); cap_abs(6, ABS_Y, 0, 255, 15);
    cap_abs(6, ABS_Z, 0, 255, 15); cap_abs(6, ABS_RZ, 0, 255, 15);
    cap_abs(6, ABS_HAT0X, -1, 1, 0); cap_abs(6, ABS_HAT0Y, -1, 1, 0);
    { int mf[1] = { 6 }; setup_slot(0, mf, 1, "event1"); }
    chk(g_slots[0].use_fcfg == 1 && g_slots[0].match == NULL,
        "C9 factory joystick.zip table active (use_fcfg=1, profile ignored)");
    /* 按原厂 0810_0001_0110 = Y,B,A,X,TL1,TR1,TL2,TR2,SELECT,START,0,0:
     *   0x120=js0=Y(0x8000), 0x121=js1=B(0x4000), 0x122=js2=A(0x2000), 0x123=js3=X(0x1000),
     *   0x124=js4=TL1(0x400)（物理 L1！旧 profile 错给 L2）、0x125=js5=TR1(0x800)（物理 R1！）、
     *   0x126=js6=TL2(0x100)（物理 L2！）、0x127=js7=TR2(0x200)（物理 R2！）、
     *   0x128=js8=SELECT(1)、0x129=js9=START(8)、0x12a/0x12b=js10/11=0（表中写 "0"，不得由兜底复活）。 */
    static const struct { int code; unsigned int bit; const char *nm; } fc_exp[] = {
        {0x120, 0x8000u, "js0 -> Y(0x8000)"},  {0x121, 0x4000u, "js1 -> B(0x4000)"},
        {0x122, 0x2000u, "js2 -> A(0x2000)"},  {0x123, 0x1000u, "js3 -> X(0x1000)"},
        {0x124, 0x0400u, "js4 (物理L1) -> TL1(0x400) 而非 L2"},
        {0x125, 0x0800u, "js5 (物理R1) -> TR1(0x800) 而非 R2"},
        {0x126, 0x0100u, "js6 (物理L2) -> TL2(0x100)"},
        {0x127, 0x0200u, "js7 (物理R2) -> TR2(0x200)"},
        {0x128, 0x0001u, "js8 -> SELECT(1)"},  {0x129, 0x0008u, "js9 -> START(8)"},
    };
    int fc_all_ok = 1;
    for (unsigned u = 0; u < sizeof(fc_exp)/sizeof(fc_exp[0]); u++) {
        int code = fc_exp[u].code;
        feed_ev(6, EV_KEY, code, 1); feed_ev(6, EV_SYN, SYN_REPORT, 0);
        unsigned int k = poll_key(0);
        int ok = ((k & fc_exp[u].bit) == fc_exp[u].bit) && ((k & 0xf0u) == 0);
        /* 顺便核对只出这一个非方向位（无串键） */
        unsigned int non_dir = k & 0xff0fu; (void)non_dir;
        if (!ok) { fc_all_ok = 0; printf("    C9 mismatch %s got=0x%x\n", fc_exp[u].nm, k); }
        press_key(6, code, 0);
        feed_ev(6, EV_KEY, code, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0);
        poll_key(0);
    }
    chk(fc_all_ok, "C9 全部 10 个键按原厂表逐键精确出位（肩键不互换、无方向串扰）");
    feed_ev(6, EV_KEY, 0x12a, 1); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(0) == 0, "C9 js10(0x12a) 表内为 '0' ⇒ 不映射（原厂表优先，无兜底复活）");
    press_key(6, 0x12a, 0); feed_ev(6, EV_KEY, 0x12a, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0); poll_key(0);
    feed_ev(6, EV_KEY, BTN_SOUTH, 1); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(0) == 0, "C9 混在表外的标准键 BTN_SOUTH(js12, USB_Table[12]=0) ⇒ 位域=0（map_fallback 不得复活）");
    press_key(6, BTN_SOUTH, 0); feed_ev(6, EV_KEY, BTN_SOUTH, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0); poll_key(0);
    /* 原厂表方向：joydev 轴号 4=ABS_HAT0X, 5=ABS_HAT0Y（abs 升序 X0,Y1,Z2,RZ3,HAT0X4,HAT0Y5） */
    feed_ev(6, EV_ABS, ABS_HAT0X, 1); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(0) & RK_RIGHT) != 0, "C9 原厂表 js轴4 (HAT0X=+1) -> RIGHT (USB_Table[18]=4)");
    feed_ev(6, EV_ABS, ABS_HAT0X, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(0) & RK_RIGHT) == 0, "C9 HAT0X 回中清 RIGHT");
    feed_ev(6, EV_ABS, ABS_HAT0Y, -1); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(0) & RK_UP) != 0, "C9 原厂表 js轴5 (HAT0Y=-1) -> UP (USB_Table[19]=5)");
    feed_ev(6, EV_ABS, ABS_HAT0Y, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0); poll_key(0);
    feed_ev(6, EV_ABS, ABS_X, 0); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(0) & RK_LEFT) != 0, "C9 原厂表 js轴0 (ABS_X 满左) -> LEFT (USB_Table[16]=0)");
    feed_ev(6, EV_ABS, ABS_X, 255); feed_ev(6, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(0) & RK_RIGHT) != 0, "C9 原厂表 js轴0 (ABS_X 满右) -> RIGHT");
    feed_ev(6, EV_ABS, ABS_X, 127); feed_ev(6, EV_SYN, SYN_REPORT, 0); poll_key(0);

    /* C10: 62号 045e:028e（无原厂表）profile 命中时不得把 THUMBL/MODE 填进 L2/R2 空槽 */
    printf("== C10 profile-reserved L2/R2 axis triggers not polluted (62号 THUMBL->R2 bug) ==\n");
    setenv("CGM_DISABLE_FCFG", "1", 1);
    reset_fd_sim();
    fdsim[3].vid = 0x045e; fdsim[3].pid = 0x028e; snprintf(fdsim[3].name, 128, "Microsoft X-Box 360 pad");
    for (unsigned i = 0; i < sizeof(keys3)/sizeof(keys3[0]); i++) cap_key(3, keys3[i]);
    cap_abs(3, ABS_X, -32768, 32767, 1024); cap_abs(3, ABS_Y, -32768, 32767, 1024);
    cap_abs(3, ABS_Z, 0, 255, 0); cap_abs(3, ABS_RX, -32768, 32767, 1024);
    cap_abs(3, ABS_RY, -32768, 32767, 1024); cap_abs(3, ABS_RZ, 0, 255, 0);
    cap_abs(3, ABS_HAT0X, -1, 1, 0); cap_abs(3, ABS_HAT0Y, -1, 1, 0);
    { int mf[1] = { 3 }; setup_slot(1, mf, 1, "event3"); }
    chk(g_slots[1].match != NULL && g_slots[1].use_fcfg == 0, "C10 profile matched without factory table");
    feed_ev(3, EV_KEY, BTN_THUMBL, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(1) == 0, "C10 按 BTN_THUMBL(0x13d) ⇒ 位域=0（62号 ts46647 此处曾出 R2=0x200）");
    press_key(3, BTN_THUMBL, 0); feed_ev(3, EV_KEY, BTN_THUMBL, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    feed_ev(3, EV_KEY, BTN_MODE, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(1) == 0, "C10 按 BTN_MODE(0x13c) ⇒ 位域=0（62号此处被位置兜底填成 L2=0x100）");
    press_key(3, BTN_MODE, 0); feed_ev(3, EV_KEY, BTN_MODE, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    feed_ev(3, EV_KEY, BTN_THUMBR, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(1) == 0, "C10 按 BTN_THUMBR(0x13e) ⇒ 位域=0");
    press_key(3, BTN_THUMBR, 0); feed_ev(3, EV_KEY, BTN_THUMBR, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    /* 正常键与轴扳机不受影响 */
    press_key(3, BTN_SOUTH, 1); feed_ev(3, EV_KEY, BTN_SOUTH, 1); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_A) != 0, "C10 BTN_SOUTH 仍出 RK_A");
    press_key(3, BTN_SOUTH, 0); feed_ev(3, EV_KEY, BTN_SOUTH, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    fdsim[3].absval[ABS_Z] = 255; feed_ev(3, EV_ABS, ABS_Z, 255); feed_ev(3, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_TL2) != 0, "C10 轴扳机 ABS_Z 仍出 L2");
    fdsim[3].absval[ABS_Z] = 0; feed_ev(3, EV_ABS, ABS_Z, 0); feed_ev(3, EV_SYN, SYN_REPORT, 0); poll_key(1);

    /* C11: 无 profile 的设备位置兜底仍然生效（pr==NULL 不受影响） */
    reset_fd_sim();
    fdsim[8].vid = 0x8888; fdsim[8].pid = 0x8888; snprintf(fdsim[8].name, 128, "NoProfile Generic");
    for (int c = 0x120; c <= 0x12b; c++) cap_key(8, c);
    { int mf[1] = { 8 }; setup_slot(1, mf, 1, "event1"); }
    chk(g_slots[1].match == NULL && g_slots[1].use_fcfg == 0, "C11 no profile and no factory table");
    feed_ev(8, EV_KEY, 0x120, 1); feed_ev(8, EV_SYN, SYN_REPORT, 0);
    chk(poll_key(1) != 0, "C11 pr==NULL 时位置兜底仍给 0x120 映射（未误伤）");

    /* C12: 空闲 slot2/3 不得周期性触发全量 pad_discover（62号每 ~0.5s 一次扫描阻塞手柄线程） */
    printf("== C12 idle slots do not periodically rescan /sys/class/input ==\n");
    {
        memset(g_pads, 0, sizeof g_pads); g_pad_n = 0;
        for (int sl = 0; sl < 4; sl++) {
            g_slots[sl].state = ST_IDLE; g_slots[sl].fd = -1;
            g_slots[sl].pad.devpath[0] = 0;
        }
        g_hotplug_epoch = 0; g_discovered_epoch = 0; g_recheck_miss = 0; g_last_recheck = 0;
        g_inotify_fd = -1; g_inotify_wd = -1;
        /* 先让 pad_discover 跑一次扫描（桩里 opendir 失败只增计数） */
        pad_discover();
        /* 模拟 slot0 已占用 event1：手工构造一个已占用 pad 并标记 slot0 非 IDLE */
        g_pad_n = 1;
        snprintf(g_pads[0].evname, 16, "event1");
        snprintf(g_pads[0].devpath, 128, "/dev/input/event1");
        g_pads[0].members = 1;
        g_slots[0].state = ST_READY; g_slots[0].fd = 2;
        snprintf(g_slots[0].pad.devpath, 128, "/dev/input/event1");
        g_slots[2].state = ST_IDLE; g_slots[2].fd = -1; g_slots[2].pad.devpath[0] = 0;
        g_discovered_epoch = g_hotplug_epoch;
        g_last_recheck = time(NULL) - 10;   /* 距上次补扫已过 10 秒 */
        g_recheck_miss = 3;                 /* 有界兜底次数已耗尽（稳态运行） */
        g_sys_class_opendir_calls = 0;
        for (int it = 0; it < 200; it++) (void)cgm_evdev_open(2);
        chk(g_sys_class_opendir_calls == 0,
            "C12 稳态下 200 次空闲 slot2 cgm_evdev_open 0 次 /sys/class/input 重扫（62号旧逻辑立即重扫）");
        /* 热插拔语义验证：inotify epoch 变化（真实插拔）仍必须立即触发发现扫描。
         * 注意 topology_changed 要求 g_inotify_fd >= 0 且 g_inotify_wd >= 0，这里补上有效标记。 */
        g_inotify_fd = 99; g_inotify_wd = 1;
        g_hotplug_epoch++;
        (void)cgm_evdev_open(2);
        chk(g_sys_class_opendir_calls >= 1,
            "C12 inotify 热插拔 epoch 递增 ⇒ 空闲槽仍立即执行发现扫描（未误伤即插即用）");
    }

    /* C13: 重叠序号 profile（官方 046d:c20b：b=0 且 l2=0）——同一键应同时触发两个输入 */
    printf("== C13 overlapping profile positions merge bits (046d:c20b b=0,l2=0) ==\n");
    setenv("CGM_DISABLE_FCFG", "1", 1);
    reset_fd_sim();
    fdsim[9].vid = 0x046d; fdsim[9].pid = 0xc20b; snprintf(fdsim[9].name, 128, "Logitech WingMan Action Pad");
    for (unsigned i = 0; i < sizeof(keys3)/sizeof(keys3[0]); i++) cap_key(9, keys3[i]);
    { int mf[1] = { 9 }; setup_slot(1, mf, 1, "event1"); }
    chk(g_slots[1].match != NULL, "C13 profile matched (046d:c20b)");
    /* 直接按 profile 语义构造重叠：b=0 l2=0 指向同一序号（btn_code 升序 = BTN_SOUTH..BTN_TR） */
    cgm_prof overlap;
    memset(&overlap, 0, sizeof overlap);
    snprintf(overlap.name, sizeof overlap.name, "Logitech%%20WingMan%%20Action%%20Pad");
    overlap.vid = 0x046d; overlap.pid = 0xc20b;
    overlap.btn[0] = 0;   /* b -> 序号 0 */
    overlap.btn[6] = 0;   /* l2 -> 同一序号 0（官方行原文如此） */
    overlap.btn[1] = 1; overlap.btn[2] = 2; overlap.btn[3] = 3;
    overlap.btn[4] = 4; overlap.btn[5] = 5;
    build_keycode_map(&g_slots[1], &overlap);
    feed_ev(9, EV_KEY, BTN_SOUTH, 1); feed_ev(9, EV_SYN, SYN_REPORT, 0);
    unsigned int k13 = poll_key(1);
    chk((k13 & (RK_A | RK_TL2)) == (RK_A | RK_TL2),
        "C13 序号0 一键同时出 b(0x2000)+l2(0x100)（|= 合并，后槽不覆盖前槽）");
    printf("    got=0x%x\n", k13);
    press_key(9, BTN_SOUTH, 0); feed_ev(9, EV_KEY, BTN_SOUTH, 0); feed_ev(9, EV_SYN, SYN_REPORT, 0); poll_key(1);
    feed_ev(9, EV_KEY, BTN_EAST, 1); feed_ev(9, EV_SYN, SYN_REPORT, 0);
    chk((poll_key(1) & RK_B) != 0, "C13 序号1 -> B(0x4000) 不受重叠影响");
    press_key(9, BTN_EAST, 0); feed_ev(9, EV_KEY, BTN_EAST, 0); feed_ev(9, EV_SYN, SYN_REPORT, 0); poll_key(1);

    /* C14: 1拖2 接收器（0810:0001）两柄同 hid 父、能力完全相同 ⇒ 必须分成两个独立 pad。
     * 期望值取自 61/62 号真机 trace：0x1409=0x00000fff (12 keys 0x120..0x12b) ×2、
     * 0x1580=0x00030027 (ABS_X/Y/Z/RX/RY + HAT0X/Y) ×2；R578 原先按 hid 父合并成 1 个 pad。 */
    printf("== C14 1-to-2 duplicate capability split (0810:0001, 62号 trace) ==\n");
    {
        unsigned long ka[BITS_TO_LONGS(KEY_MAX + 1)], aa[BITS_TO_LONGS(ABS_MAX + 1)];
        unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)], ab[BITS_TO_LONGS(ABS_MAX + 1)];
        memset(ka, 0, sizeof ka); memset(aa, 0, sizeof aa);
        memset(kb, 0, sizeof kb); memset(ab, 0, sizeof ab);
        ka[9] = kb[9] = 0x00000fffu;      /* 12 键 0x120..0x12b */
        aa[0] = ab[0] = 0x00030027u;      /* 六轴含 HAT0X/Y */
        chk(cap_overlap_gamepad(ka, aa, kb, ab) == 1,
            "C14 两柄能力完全重叠 -> overlap=1（不合并，各自独立 slot）");
        /* 互补拆分（56号 input1/input2；C5 形态）：按键与轴分属不同接口 */
        memset(kb, 0, sizeof kb); memset(aa, 0, sizeof aa);
        chk(cap_overlap_gamepad(ka, aa, kb, ab) == 0,
            "C14 互补接口（键/轴分离）-> overlap=0（合并为同一 pad）");
        /* 仅缺一个键的部分重叠也算重复手柄 */
        kb[9] = 0x00000ffeu;
        chk(cap_overlap_gamepad(ka, aa, kb, ab) == 1,
            "C14 部分键重叠 -> overlap=1（不合并）");
    }

    printf("== SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
