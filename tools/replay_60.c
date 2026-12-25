/* replay_60.c —— 把 60号真机真实 read 到的事件流原样喂给产品 evdev 代码，统计各 slot 位域出现过的位。
 * 用法: ./replay_60 <events.txt> <db_path>
 * 编译时指定 EV_SRC 宏为要测的 evdev_gamepad.c 路径（同一测试同时跑旧版与新版做 A/B）。 */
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

#ifndef HAT_SNAP_VAL
#define HAT_SNAP_VAL 0
#endif
#ifndef EV_SRC
#define EV_SRC "../src/upgrade/evdev_gamepad.c"
#endif
int rpl_fstat(int fd, struct stat *st);
#define fstat rpl_fstat
#include EV_SRC
#undef fstat

static struct {
    unsigned long long keyb[24];
    unsigned long long capb[24];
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
    if (nr >= 0x40 && nr < 0x80) { int a = nr - 0x40; struct input_absinfo *ai = arg; memset(ai, 0, sizeof(*ai)); ai->value = (a == ABS_HAT0X || a == ABS_HAT0Y) ? HAT_SNAP_VAL : F[fd].absval[a]; ai->minimum = F[fd].absmin[a]; ai->maximum = F[fd].absmax[a]; ai->flat = F[fd].absflat[a]; return 0; }
    if (nr == 0x02) { struct input_id *id = arg; memset(id, 0, sizeof(*id)); id->vendor = (fd < 100) ? 0x0810 : 0x045e; id->product = (fd < 100) ? 1 : 0x028e; return 0; }
    if (nr == 0x06) { const char *nm = (fd < 100) ? "Generic 0810" : "Microsoft X-Box 360 pad"; size_t L = strlen(nm)+1; memcpy(arg, nm, L < size ? L : size); return L; }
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
    /* 复刻 60号: slot1 = 0810 (event1+event2, fd 4 + fd 5), slot2 = 045e:028e (fd 6) */
    int cap4[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START };
    for (unsigned i = 0; i < sizeof(cap4)/sizeof(cap4[0]); i++) {
        int c = cap4[i];
        F[4].capb[c / 64] |= 1ULL << (c % 64);
    }
    F[4].absmin[ABS_X] = 0; F[4].absmax[ABS_X] = 255; F[4].absval[ABS_X] = 127;
    F[4].absmin[ABS_Y] = 0; F[4].absmax[ABS_Y] = 255; F[4].absval[ABS_Y] = 127;
    { slot_t *s = &g_slots[1]; memset(s, 0, sizeof(*s)); for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
      s->fd = 4; s->mfd[0] = 4; s->mfd[1] = 5; s->mfd_n = 2; s->pad.rdev = F[4].rdev;
      strcpy(s->pad.evname, "event1"); strcpy(s->pad.devpath, "/dev/input/event1"); s->pad.members = 2; s->state = ST_OPEN;
      slot_calibrate(1); }
    int cap6[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START };
    for (unsigned i = 0; i < sizeof(cap6)/sizeof(cap6[0]); i++) { int c = cap6[i]; F[6].capb[c/64] |= 1ULL << (c%64); }
    F[6].absmin[ABS_X] = -32768; F[6].absmax[ABS_X] = 32767;
    F[6].absmin[ABS_Y] = -32768; F[6].absmax[ABS_Y] = 32767;
    F[6].absmin[ABS_HAT0X] = -1; F[6].absmax[ABS_HAT0X] = 1;
    F[6].absmin[ABS_HAT0Y] = -1; F[6].absmax[ABS_HAT0Y] = 1;
    { slot_t *s = &g_slots[2]; memset(s, 0, sizeof(*s)); for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
      s->fd = 6; s->mfd[0] = 6; s->mfd_n = 1; s->pad.rdev = F[6].rdev;
      strcpy(s->pad.evname, "event3"); strcpy(s->pad.devpath, "/dev/input/event3"); s->pad.members = 1; s->state = ST_OPEN;
      slot_calibrate(2); }
    printf("slot1 (0810) profile=%s  slot2 (045e) profile=%s\n",
           cgm_evdev_profile_name(1) ? cgm_evdev_profile_name(1) : "(null)",
           cgm_evdev_profile_name(2) ? cgm_evdev_profile_name(2) : "(null)");
    FILE *fp = fopen(argv[1], "r");
    int ts, fd, type, code, val, last_ts = -1, batch_count = 0;
    while (fscanf(fp, "%d %d %d %d %d", &ts, &fd, &type, &code, &val) == 5) {
        int target_fd = (fd == 9) ? 4 : (fd == 10 ? 5 : 6);
        /* 同批多次 poll：每个事件投一次即 poll（保守：逐条应用） */
        push(target_fd, type, code, val);
        ever[1] |= cgm_evdev_poll(1);
        ever[2] |= cgm_evdev_poll(2);
        last_ts = ts; batch_count++;
    }
    (void)last_ts;
    printf("输入事件总数=%d\n", batch_count);
    printf("slot1 出现过的位 OR = 0x%08x  [", ever[1]);
    unsigned bits[14] = {1,8,0x10,0x20,0x40,0x80,0x100,0x200,0x400,0x800,0x1000,0x2000,0x4000,0x8000};
    const char *names[14] = {"SEL","ST","UP","RT","DN","LF","TL2","TR2","TL1","TR1","X","A","B","Y"};
    int first = 1;
    for (int i = 0; i < 14; i++) if (ever[1] & bits[i]) { printf("%s%s", first?"":",", names[i]); first = 0; }
    printf("]\n");
    printf("slot2 出现过的位 OR = 0x%08x  [", ever[2]);
    first = 1;
    for (int i = 0; i < 14; i++) if (ever[2] & bits[i]) { printf("%s%s", first?"":",", names[i]); first = 0; }
    printf("]\n");
    return 0;
}
