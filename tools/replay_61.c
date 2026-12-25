/* replay_61.c —— 61号真实事件流 A/B 回放（复刻 61号实测设备能力与 hat 快照特征）
 * 用法: ./replay_61 <events> <db> ; 编译用 -DEV_SRC 指定被测 evdev_gamepad.c
 * 61号实测：0810(双接口) 键码 0x120..0x12b、ABS_X/Y/Z/RZ+HAT；045e 标准 11 键 + 全轴；
 *           真机 hat 的 EVIOCGABS 低频快照 26 次全为 0（探针 0x1e80 实测）⇒ HAT_SNAP=0。
 */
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

void RARCH_LOG(char *fmt, ...) { (void)fmt; }
void cgm_probe_io(int tag, unsigned a, unsigned b) { (void)tag; (void)a; (void)b; }

#ifndef EV_SRC
#define EV_SRC "../src/upgrade/evdev_gamepad.c"
#endif
int rpl_fstat(int fd, struct stat *st);
#define fstat rpl_fstat
#include EV_SRC
#undef fstat

static struct {
    unsigned long long keyb[24], capb[24];
    long absval[64], absmin[64], absmax[64], absflat[64];
    struct input_event q[65536];
    int qn, qpos;
    unsigned long long rdev;
} F[32];

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    unsigned nr = req & 0xff, size = (req >> 16) & 0x3fff;
    if (nr >= 0x20 && nr < 0x40 && size >= 8) {
        int ev = nr - 0x20;
        if (ev == EV_KEY) { memset(arg, 0, size); memcpy(arg, F[fd].capb, size < 192 ? size : 192); return size; }
        if (ev == EV_ABS) { memset(arg, 0, size); unsigned char *bm = arg; for (int a = 0; a < 64; a++) if (F[fd].absmax[a] > F[fd].absmin[a]) bm[a/8] |= 1u << (a%8); return size; }
        return 0;
    }
    if (nr == 0x18 && size) { memset(arg, 0, size); memcpy(arg, F[fd].keyb, size < 192 ? size : 192); return size; }
    if (nr >= 0x40 && nr < 0x80) {
        int a = nr - 0x40; struct input_absinfo *ai = arg; memset(ai, 0, sizeof(*ai));
        ai->value = (a == ABS_HAT0X || a == ABS_HAT0Y) ? 0 : F[fd].absval[a];   /* 61号实测 hat 快照恒 0 */
        ai->minimum = F[fd].absmin[a]; ai->maximum = F[fd].absmax[a]; ai->flat = F[fd].absflat[a];
        return 0;
    }
    if (nr == 0x02) { struct input_id *id = arg; memset(id, 0, sizeof(*id)); id->vendor = (fd < 100) ? 0x0810 : 0x045e; id->product = (fd < 100) ? 1 : 0x028e; return 0; }
    if (nr == 0x06) { const char *nm = (fd < 100) ? "Twin USB Joystick" : "Microsoft X-Box 360 pad"; size_t L = strlen(nm)+1; memcpy(arg, nm, L < size ? L : size); return L; }
    if (nr == 0x01) { *(int *)arg = 0x110; return 0; }
    errno = ENOTTY; return -1;
}
int rpl_fstat(int fd, struct stat *st) { memset(st, 0, sizeof(*st)); st->st_rdev = F[fd].rdev; return 0; }
ssize_t __wrap_read(int fd, void *b, size_t n)
{
    if (F[fd].qpos >= F[fd].qn) { errno = EAGAIN; return -1; }
    int maxev = (int)(n / sizeof(struct input_event));
    int avail = F[fd].qn - F[fd].qpos, cnt = avail < maxev ? avail : maxev;
    memcpy(b, &F[fd].q[F[fd].qpos], cnt * sizeof(struct input_event));
    F[fd].qpos += cnt;
    return cnt * (int)sizeof(struct input_event);
}
int __wrap_open(const char *p, int f, ...) { (void)p; (void)f; errno = ENOENT; return -1; }
int __wrap_close(int fd) { (void)fd; return 0; }
int __wrap_inotify_init1(int fl) { (void)fl; errno = ENOSYS; return -1; }
int __wrap_inotify_add_watch(int fd, const char *p, unsigned m) { (void)fd; (void)p; (void)m; errno = ENOSYS; return -1; }

static void setk(int fd, int code, int down)
{
    int wi = code / 64, bi = code % 64;
    if (down) F[fd].keyb[wi] |= (1ULL << bi); else F[fd].keyb[wi] &= ~(1ULL << bi);
}
static void push(int fd, unsigned type, unsigned code, int val)
{
    struct input_event e; memset(&e, 0, sizeof e);
    e.type = type; e.code = code; e.value = val;
    F[fd].q[F[fd].qn++] = e;
    if (type == EV_KEY) setk(fd, (int)code, val != 0);
    if (type == EV_ABS && code < 64) F[fd].absval[code] = val;
}
static unsigned int ever[4];

int main(int argc, char **argv)
{
    setenv("CGM_CTRL_DB", argv[2], 1);
    load_db(NULL);
    for (int f = 0; f < 32; f++) F[f].rdev = 0x10000 + f;
    for (int c = 0x120; c <= 0x12b; c++) F[4].capb[c/64] |= 1ULL << (c%64);
    F[4].capb[9] |= 0; F[5].capb[9] = 0;
    F[4].absmin[ABS_X] = 0; F[4].absmax[ABS_X] = 255; F[4].absval[ABS_X] = 127;
    F[4].absmin[ABS_Y] = 0; F[4].absmax[ABS_Y] = 255; F[4].absval[ABS_Y] = 127;
    F[4].absmin[ABS_HAT0X] = -1; F[4].absmax[ABS_HAT0X] = 1; F[4].absmin[ABS_HAT0Y] = -1; F[4].absmax[ABS_HAT0Y] = 1;
    { slot_t *s = &g_slots[1]; memset(s, 0, sizeof(*s)); for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
      s->fd = 4; s->mfd[0] = 4; s->mfd[1] = 5; s->mfd_n = 2; s->pad.rdev = F[4].rdev;
      strcpy(s->pad.evname, "event1"); strcpy(s->pad.devpath, "/dev/input/event1"); s->pad.members = 2; s->state = ST_OPEN;
      slot_calibrate(1); }
    int c6[] = {0x130,0x131,0x133,0x134,0x136,0x137,0x13a,0x13b,0x13c,0x13d,0x13e};
    for (unsigned i = 0; i < sizeof(c6)/sizeof(c6[0]); i++) { int c = c6[i]; F[6].capb[c/64] |= 1ULL << (c%64); }
    F[6].absmin[ABS_X] = -32768; F[6].absmax[ABS_X] = 32767;
    F[6].absmin[ABS_Y] = -32768; F[6].absmax[ABS_Y] = 32767;
    F[6].absmin[ABS_Z] = 0; F[6].absmax[ABS_Z] = 255;
    F[6].absmin[ABS_RX] = -32768; F[6].absmax[ABS_RX] = 32767;
    F[6].absmin[ABS_RY] = -32768; F[6].absmax[ABS_RY] = 32767;
    F[6].absmin[ABS_RZ] = 0; F[6].absmax[ABS_RZ] = 255;
    F[6].absmin[ABS_HAT0X] = -1; F[6].absmax[ABS_HAT0X] = 1; F[6].absmin[ABS_HAT0Y] = -1; F[6].absmax[ABS_HAT0Y] = 1;
    { slot_t *s = &g_slots[2]; memset(s, 0, sizeof(*s)); for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
      s->fd = 6; s->mfd[0] = 6; s->mfd_n = 1; s->pad.rdev = F[6].rdev;
      strcpy(s->pad.evname, "event3"); strcpy(s->pad.devpath, "/dev/input/event3"); s->pad.members = 1; s->state = ST_OPEN;
      slot_calibrate(2); }
    printf("0810 profile=%s  045e profile=%s\n",
           cgm_evdev_profile_name(1) ? cgm_evdev_profile_name(1) : "(null)",
           cgm_evdev_profile_name(2) ? cgm_evdev_profile_name(2) : "(null)");
    FILE *fp = fopen(argv[1], "r");
    int ts, fd, type, code, val, cnt = 0;
    while (fscanf(fp, "%d %d %d %d %d", &ts, &fd, &type, &code, &val) == 5) {
        int target = (fd == 9) ? 4 : (fd == 10 ? 5 : 6);
        push(target, type, code, val);
        ever[1] |= cgm_evdev_poll(1);
        ever[2] |= cgm_evdev_poll(2);
        cnt++;
    }
    printf("输入事件=%d\n", cnt);
    const char *names[14] = {"SEL","ST","UP","RT","DN","LF","TL2","TR2","TL1","TR1","X","A","B","Y"};
    unsigned bits[14] = {1,8,0x10,0x20,0x40,0x80,0x100,0x200,0x400,0x800,0x1000,0x2000,0x4000,0x8000};
    for (int sl = 1; sl <= 2; sl++) {
        printf("slot%d 出现过的位 OR = 0x%08x  [", sl, ever[sl]);
        int first = 1;
        for (int i = 0; i < 14; i++) if (ever[sl] & bits[i]) { printf("%s%s", first?"":",", names[i]); first = 0; }
        printf("]\n");
    }
    return 0;
}
