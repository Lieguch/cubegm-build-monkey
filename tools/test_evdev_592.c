/* ============================================================
 * test_evdev_592.c —— R592 忠于内核 joydev 1:1 机制的发现门禁
 *
 * 原始机制（kernel drivers/input/joydev.c: joydev_connect + 原厂 ReadUSBJoy）：
 *   joydev 对每个满足 is_joystick 的 input_dev 独立分配一个 jsN（不按 hid 父
 *   分组、不比较能力位图）；原厂 ReadUSBJoy 逐槽 open("/dev/input/js0..js3")。
 *   ⇒ 1 个 is_gamepad eventN = 1 个 logical pad = 1 个 slot，无论同 hid 父下
 *   接了几个手柄、名字/ID/能力是否相同。
 *
 * 本门禁用桩 sysfs 真实驱动 pad_discover()，外部期望含：
 *   A 同 hid 父 + 62号真机完全相同能力（1拖2 两柄）⇒ 2 pad
 *   B 同 hid 父 + 不同手柄名字与 VID:PID ⇒ 2 pad，各自按 ID/name 命中独立 profile
 *   C 同 hid 父 + 互补能力（R578 旧合并场景）⇒ 仍 2 pad（不合并，忠于 joydev）
 *   D 同 hid 父 + 3 个不同手柄名字 ⇒ 3 pad
 *
 * 编译：
 *   gcc -O1 -g -I src/upgrade \
 *     -Wl,--wrap=read,--wrap=ioctl,--wrap=fstat,--wrap=fstat64,--wrap=open,--wrap=close \
 *     -Wl,--wrap=opendir,--wrap=readdir,--wrap=closedir,--wrap=readlink,--wrap=realpath \
 *     -Wl,--wrap=inotify_init1,--wrap=inotify_add_watch \
 *     tools/test_evdev_592.c -o test_evdev_592
 * 运行: ./test_evdev_592 <controller_db.txt>
 * ============================================================ */
#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <linux/input.h>

void RARCH_LOG(char *fmt, ...) { (void)fmt; }
void cgm_probe_io(int tag, unsigned a, unsigned b) { (void)tag; (void)a; (void)b; }

int r592_fstat(int fd, struct stat *st);
#define fstat r592_fstat
#include "../src/upgrade/evdev_gamepad.c"
#undef fstat

/* ---------------- 桩：/dev/input/eventN + sysfs ---------------- */
#define NFD 16
static struct {
    int in_use;
    unsigned long long rdev;
    unsigned long capb[BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
    long absmin[64], absmax[64], absflat[64], absval[64];
    unsigned short vid, pid;
    char name[128];
} fdsim[NFD];

static const char *g_ev_names[4];
static int g_ev_count;
static const char *g_ev_rel[4];
static const char *g_ev_abs[4];
static int g_dir_pos;

static void set_bit_ulong(unsigned long *bits, int code)
{
    bits[code / (int)(sizeof(unsigned long) * 8)] |= 1UL << (code % (int)(sizeof(unsigned long) * 8));
}

static void fd_reset(int idx)
{
    memset(&fdsim[idx], 0, sizeof fdsim[idx]);
    fdsim[idx].vid = 0x0810; fdsim[idx].pid = 0x0001;
    snprintf(fdsim[idx].name, sizeof fdsim[idx].name, "Twin USB Joystick");
    fdsim[idx].rdev = 0x1000 + idx;
}

/* 62号真机 trace：0x1409=0x00000fff (0x120..0x12b) + 0x1580=0x00030027 */
static void cap_0810(int idx)
{
    for (int b = 0x120; b <= 0x12b; b++) set_bit_ulong(fdsim[idx].capb, b);
    static const int ax[] = { ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_HAT0X, ABS_HAT0Y };
    for (unsigned i = 0; i < sizeof ax / sizeof ax[0]; i++) {
        fdsim[idx].absmin[ax[i]] = -1; fdsim[idx].absmax[ax[i]] = 1;
    }
}

static void sysfs_reset(void)
{
    for (int i = 0; i < 4; i++) {
        g_ev_names[i] = NULL; g_ev_rel[i] = NULL; g_ev_abs[i] = NULL;
        fd_reset(i);
    }
    g_ev_count = 0; g_dir_pos = 0;
}

static void sysfs_add(int idx, const char *rel, const char *abs)
{
    static char nm[4][16];
    snprintf(nm[idx], sizeof nm[idx], "event%d", idx);
    g_ev_names[g_ev_count++] = nm[idx];
    g_ev_rel[idx] = rel;
    g_ev_abs[idx] = abs;
}

/* 同一 hid 父：/sys/devices/usb/0003:0810:0001.0001/input/inputN */
static const char *REL_HID(int n)
{
    static char b[4][160];
    snprintf(b[n], sizeof b[n], "../../devices/usb/0003:0810:0001.0001/input/input%d", n);
    return b[n];
}
static const char *ABS_HID(int n)
{
    static char b[4][160];
    snprintf(b[n], sizeof b[n], "/sys/devices/usb/0003:0810:0001.0001/input/input%d", n);
    return b[n];
}

static const char *strrstr_local(const char *hay, const char *needle)
{
    const char *last = NULL, *cur = hay;
    while ((cur = strstr(cur, needle)) != NULL) { last = cur; cur++; }
    return last;
}

static int ev_index_from_path(const char *p)
{
    const char *s = strstr(p, "event");
    if (!s) return -1;
    int n = atoi(s + 5);
    return (n >= 0 && n < 4) ? n : -1;
}

void *__wrap_opendir(const char *p)
{
    if (p && strcmp(p, "/sys/class/input") == 0) { g_dir_pos = 0; return (void *)0x1; }
    errno = ENOENT; return NULL;
}
struct dirent *__wrap_readdir(void *dp)
{
    static struct dirent de;
    if (dp != (void *)0x1 || g_dir_pos >= g_ev_count) return NULL;
    memset(&de, 0, sizeof de);
    snprintf(de.d_name, sizeof de.d_name, "%s", g_ev_names[g_dir_pos++]);
    return &de;
}
int __wrap_closedir(void *dp) { (void)dp; return 0; }

ssize_t __wrap_readlink(const char *p, char *buf, size_t cap)
{
    int idx = ev_index_from_path(p);
    if (idx >= 0 && g_ev_rel[idx]) {
        size_t L = strlen(g_ev_rel[idx]) + 1;
        if (L > cap) L = cap;
        memcpy(buf, g_ev_rel[idx], L);
        return (ssize_t)(L - 1);
    }
    if (strstr(p, "/0003:0810:0001.0001/subsystem")) {
        const char *s = "../../class/hid";
        size_t L = strlen(s) + 1;
        if (L > cap) L = cap;
        memcpy(buf, s, L);
        return (ssize_t)(L - 1);
    }
    errno = EINVAL; return -1;
}
char *__wrap_realpath(const char *p, char *resolved)
{
    int idx = ev_index_from_path(p);
    if (idx < 0) {
        const char *s = strrstr_local(p, "input");
        if (s) { int n = atoi(s + 5); if (n >= 0 && n < 4) idx = n; }
    }
    if (idx >= 0 && g_ev_abs[idx]) {
        strcpy(resolved, g_ev_abs[idx]);
        return resolved;
    }
    errno = ENOENT; return NULL;
}

int __wrap_open(const char *p, int f, ...)
{
    (void)f;
    int idx = ev_index_from_path(p);
    if (idx >= 0) { fdsim[idx].in_use = 1; return idx; }
    errno = ENOENT; return -1;
}
int __wrap_close(int fd) { (void)fd; return 0; }

ssize_t __wrap_read(int fd, void *b, size_t n)
{
    (void)fd; (void)b; (void)n;
    errno = EAGAIN; return -1;
}
int __wrap_inotify_init1(int fl) { (void)fl; errno = ENOSYS; return -1; }
int __wrap_inotify_add_watch(int fd, const char *p, unsigned m) { (void)fd; (void)p; (void)m; errno = ENOSYS; return -1; }

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd < 0 || fd >= NFD) { errno = EBADF; return -1; }
    unsigned int nr = (unsigned int)(req & 0xff);
    unsigned int size = (unsigned int)((req >> 16) & 0x3fff);
    if (nr >= 0x20 && nr < 0x40 && size >= 8) {
        int ev = (int)nr - 0x20;
        if (ev == EV_KEY) {
            memset(arg, 0, size);
            size_t copy = size < sizeof(fdsim[fd].capb) ? size : sizeof(fdsim[fd].capb);
            memcpy(arg, fdsim[fd].capb, copy);
            return (int)size;
        }
        if (ev == EV_ABS) {
            memset(arg, 0, size);
            unsigned char *bm = (unsigned char *)arg;
            for (int a = 0; a < 64; a++)
                if (fdsim[fd].absmax[a] > fdsim[fd].absmin[a]) bm[a / 8] |= (unsigned char)(1u << (a % 8));
            return (int)size;
        }
        return 0;
    }
    if (nr == 0x18 && size > 0) {
        memset(arg, 0, size);
        size_t copy = size < sizeof(fdsim[fd].keyb) ? size : sizeof(fdsim[fd].keyb);
        memcpy(arg, fdsim[fd].keyb, copy);
        return (int)size;
    }
    if (nr >= 0x40 && nr < 0x80) {
        int a = (int)nr - 0x40;
        struct input_absinfo *ai = (struct input_absinfo *)arg;
        memset(ai, 0, sizeof(*ai));
        ai->value = (int)fdsim[fd].absval[a];
        ai->minimum = (int)fdsim[fd].absmin[a];
        ai->maximum = (int)fdsim[fd].absmax[a];
        ai->flat = (int)fdsim[fd].absflat[a];
        return 0;
    }
    if (nr == 0x02) {   /* EVIOCGID */
        struct input_id *id = (struct input_id *)arg;
        memset(id, 0, sizeof(*id));
        id->vendor = fdsim[fd].vid; id->product = fdsim[fd].pid; id->version = 0x0111;
        return 0;
    }
    if (nr == 0x06) {   /* EVIOCGNAME */
        size_t L = strlen(fdsim[fd].name) + 1;
        size_t n = size < (unsigned int)L ? size : (unsigned int)L;
        memcpy(arg, fdsim[fd].name, n);
        return (int)n;
    }
    errno = ENOTTY; return -1;
}
int r592_fstat(int fd, struct stat *st)
{
    if (fd < 0 || fd >= NFD) { errno = EBADF; return -1; }
    memset(st, 0, sizeof(*st));
    st->st_rdev = (dev_t)fdsim[fd].rdev;
    st->st_mode = S_IFCHR | 0666;
    return 0;
}
int __wrap_fstat64(int fd, struct stat64 *st)
{
    struct stat tmp;
    int r = r592_fstat(fd, &tmp);
    if (r == 0) { memset(st, 0, sizeof(*st)); st->st_rdev = tmp.st_rdev; st->st_mode = tmp.st_mode; }
    return r;
}

static int fails, passes;
static void chk(int cond, const char *msg)
{
    if (cond) { passes++; printf("  PASS %s\n", msg); }
    else { fails++; printf("  FAIL %s\n", msg); }
}

/* 断言桩构造的拓扑确为「同一 hid 父」（避免假绿） */
static int same_hid_parent(int a, int b)
{
    const char *pa = strstr(g_ev_abs[a], "/0003:0810:0001.0001");
    const char *pb = strstr(g_ev_abs[b], "/0003:0810:0001.0001");
    return pa && pb && !strncmp(pa, pb, strlen("/0003:0810:0001.0001"));
}

int main(int argc, char **argv)
{
    const char *dbp = (argc > 1) ? argv[1] : "golden/sdcard_min/controller_db.txt";
    load_db(dbp);

    /* A: 同 hid 父 + 62号真机完全相同能力（1拖2 两柄） */
    printf("== A 1-to-2 identical caps under same HID parent (62号) ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    cap_0810(0); cap_0810(1);
    pad_discover();
    chk(same_hid_parent(0, 1), "A 拓扑确为同一 hid 父");
    chk(g_pad_n == 2, "A 两柄分成 2 个独立 logical pad（joydev 1:1）");
    chk(g_pads[0].members == 1 && g_pads[1].members == 1, "A members=1+1");
    chk(!strcmp(g_pads[0].evname, "event0") && !strcmp(g_pads[1].evname, "event1"),
        "A 两柄主 event 节点独立");

    /* B: 同 hid 父 + 不同手柄名字与 VID:PID（用户指定的测试形态） */
    printf("== B different controller names/IDs under same HID parent ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    cap_0810(0); cap_0810(1);
    fdsim[0].vid = 0x0810; fdsim[0].pid = 0x0001;
    snprintf(fdsim[0].name, sizeof fdsim[0].name, "Twin USB Joystick");
    fdsim[1].vid = 0x28de; fdsim[1].pid = 0x11ff;
    snprintf(fdsim[1].name, sizeof fdsim[1].name, "Microsoft X-Box 360 pad");
    pad_discover();
    chk(same_hid_parent(0, 1), "B 拓扑确为同一 hid 父");
    chk(g_pad_n == 2, "B 不同名字/ID 分成 2 个 pad");
    {
        const cgm_prof *p0 = match_prof(fdsim[0].vid, fdsim[0].pid, fdsim[0].name);
        const cgm_prof *p1 = match_prof(fdsim[1].vid, fdsim[1].pid, fdsim[1].name);
        chk(p0 && p1 && p0 != p1, "B 两个 pad 各自命中独立 profile（不串味）");
        chk(p0 && !strcmp(p0->name, "Twin USB Joystick"), "B pad0 -> Twin USB Joystick");
        chk(p1 && !strcmp(p1->name, "Microsoft X-Box 360 pad"), "B pad1 -> Microsoft X-Box 360 pad");
    }

    /* C: 同 hid 父 + 互补能力（R578 旧合并场景）—— 忠于 joydev 仍不合并 */
    printf("== C complementary caps under same HID parent (joydev 1:1) ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    for (int b = 0x120; b <= 0x12b; b++) set_bit_ulong(fdsim[0].capb, b);
    set_bit_ulong(fdsim[1].capb, 0x130); set_bit_ulong(fdsim[1].capb, 0x131);
    fdsim[1].absmin[ABS_X] = -1; fdsim[1].absmax[ABS_X] = 1;
    fdsim[1].absmin[ABS_Y] = -1; fdsim[1].absmax[ABS_Y] = 1;
    pad_discover();
    chk(g_pad_n == 2, "C 互补能力仍为 2 个 pad（不按 hid 父合并）");

    /* D: 同 hid 父 + 3 个不同手柄名字 */
    printf("== D three different names under same HID parent ==\n");
    sysfs_reset();
    for (int i = 0; i < 3; i++) {
        sysfs_add(i, REL_HID(i), ABS_HID(i));
        cap_0810(i);
    }
    fdsim[0].vid = 0x0810; fdsim[0].pid = 0x0001; snprintf(fdsim[0].name, 128, "Twin USB Joystick");
    fdsim[1].vid = 0x28de; fdsim[1].pid = 0x11ff; snprintf(fdsim[1].name, 128, "Microsoft X-Box 360 pad");
    fdsim[2].vid = 0x054c; fdsim[2].pid = 0x0cda; snprintf(fdsim[2].name, 128, "Sony Interactive Entertainment Controller");
    pad_discover();
    chk(g_pad_n == 3, "D 三个不同名字分成 3 个 pad");
    {
        const cgm_prof *p0 = match_prof(fdsim[0].vid, fdsim[0].pid, fdsim[0].name);
        const cgm_prof *p1 = match_prof(fdsim[1].vid, fdsim[1].pid, fdsim[1].name);
        const cgm_prof *p2 = match_prof(fdsim[2].vid, fdsim[2].pid, fdsim[2].name);
        chk(p0 && p1 && p2 && p0 != p1 && p1 != p2 && p0 != p2,
            "D 三个 profile 两两不同（按各自 ID/name 识别）");
    }

    printf("== SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
