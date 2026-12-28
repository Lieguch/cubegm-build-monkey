/* ============================================================
 * test_evdev_591.c —— 1拖2 同 HID 父多 eventN 发现/合并门禁（R591）
 *
 * 背景：QEMU uinput 装置无 hid 父（input_hid_parent 返回 -1 ⇒ hids[i][0]==0），
 *       426 条 profile sweep 从未进入 pad_discover 的 hid 父合并分支 ⇒ 对
 *       「1拖2 两柄被识别为同一个」覆盖为 0。本门禁用桩 sysfs 真实驱动
 *       pad_discover()，外部期望取自 61/62 号真机 trace 位图：
 *         IOEV tag=E a=0x00001409 b=0x00000fff (12 键 0x120..0x12b) ×2
 *         IOEV tag=E a=0x00001580 b=0x00030027 (6 轴含 HAT0X/Y) ×2
 *         IOEV tag=E a=0x00000010 b=0x00000002 (pad_merge=2，缺陷)
 *
 * 双向断言：
 *   A 同 hid 父 + 能力重叠（1拖2 两柄）⇒ g_pad_n==2, members==1+1（不合并）
 *   B 同 hid 父 + 能力互补（56号 input1/input2 轴键分离）⇒ g_pad_n==1, members==2
 *   C 同 hid 父 + 部分重叠 ⇒ g_pad_n==2（不合并）
 *
 * 编译（x86 或 ARM）：
 *   gcc -O1 -g -I src/upgrade \
 *     -Wl,--wrap=read,--wrap=ioctl,--wrap=fstat,--wrap=fstat64,--wrap=open,--wrap=close \
 *     -Wl,--wrap=opendir,--wrap=readdir,--wrap=closedir,--wrap=readlink,--wrap=realpath \
 *     -Wl,--wrap=inotify_init1,--wrap=inotify_add_watch \
 *     tools/test_evdev_591.c -o test_evdev_591
 * 运行: ./test_evdev_591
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

int r591_fstat(int fd, struct stat *st);
#define fstat r591_fstat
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

static const char *g_ev_names[4];     /* "/sys/class/input" 列举的 eventN */
static int g_ev_count;
static const char *g_ev_rel[4];       /* readlink("/sys/class/input/eventN") */
static const char *g_ev_abs[4];       /* realpath(full) */
static int g_dir_pos;

static void set_bit_ulong(unsigned long *bits, int code)
{
    bits[code / (int)(sizeof(unsigned long) * 8)] |= 1UL << (code % (int)(sizeof(unsigned long) * 8));
}

static void fd_reset(int idx)
{
    memset(&fdsim[idx], 0, sizeof fdsim[idx]);
    fdsim[idx].vid = 0x0810; fdsim[idx].pid = 0x0001;
    snprintf(fdsim[idx].name, sizeof fdsim[idx].name, "1-to-2 pad");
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

/* 同 HID 父：/sys/devices/usb/0003:0810:0001.0001/input/inputN */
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
    /* input_hid_parent 逐层查 <dir>/subsystem；在 hid 父层返回以 "/hid" 结尾的串 */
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
        /* input_hid_parent 拼出 /sys/class/input/<相对路径>，末段是 inputN */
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
    errno = ENOTTY; return -1;
}
int r591_fstat(int fd, struct stat *st)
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
    int r = r591_fstat(fd, &tmp);
    if (r == 0) { memset(st, 0, sizeof(*st)); st->st_rdev = tmp.st_rdev; st->st_mode = tmp.st_mode; }
    return r;
}

static int fails, passes;
static void chk(int cond, const char *msg)
{
    if (cond) { passes++; printf("  PASS %s\n", msg); }
    else { fails++; printf("  FAIL %s\n", msg); }
}

int main(void)
{
    /* A: 1拖2 双柄同 hid 父、能力完全相同（62号真机位图） */
    printf("== A 1-to-2 duplicate caps under same HID parent (62号) ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    cap_0810(0); cap_0810(1);
    pad_discover();
    chk(g_pad_n == 2, "A 两柄分成 2 个独立 logical pad（不合并）");
    chk(g_pads[0].members == 1 && g_pads[1].members == 1, "A members=1+1（各自单接口）");
    chk(g_pads[0].hid_devpath[0] != 0 && !strcmp(g_pads[0].hid_devpath, g_pads[1].hid_devpath), "A 共享同一非空 hid 父（拓扑确为 1拖2）");
    chk(g_pads[0].evname[0] && g_pads[1].evname[0] && strcmp(g_pads[0].evname, g_pads[1].evname),
        "A 主 event 节点不同（可分别分配 slot0/slot1）");

    /* B: 同 hid 父 + 能力互补（56号 input1/input2 轴键分离） */
    printf("== B complementary interfaces under same HID parent (56号) ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    for (int b = 0x120; b <= 0x12b; b++) set_bit_ulong(fdsim[0].capb, b);
    /* event1 持独立键码 + 轴，双方均满足 is_gamepad 且能力互补 */
    set_bit_ulong(fdsim[1].capb, 0x130); set_bit_ulong(fdsim[1].capb, 0x131);
    fdsim[1].absmin[ABS_X] = -1; fdsim[1].absmax[ABS_X] = 1;
    fdsim[1].absmin[ABS_Y] = -1; fdsim[1].absmax[ABS_Y] = 1;
    pad_discover();
    chk(g_pad_n == 1 && g_pads[0].members == 2, "B 互补接口合并为 1 个 pad / 2 个成员（R578 不回退）");

    /* C: 同 hid 父 + 部分键重叠（仅少一键，仍属重复手柄） */
    printf("== C partial key overlap under same HID parent ==\n");
    sysfs_reset();
    sysfs_add(0, REL_HID(0), ABS_HID(0));
    sysfs_add(1, REL_HID(1), ABS_HID(1));
    cap_0810(0); cap_0810(1);
    /* 去掉 event1 的一个键，制造部分重叠 */
    fdsim[1].capb[9] &= ~(1UL << 11);
    pad_discover();
    chk(g_pad_n == 2, "C 部分重叠仍不合并（防漏网）");

    printf("== SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
