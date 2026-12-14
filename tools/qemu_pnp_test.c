/* ============================================================
 * qemu_pnp_test.c —— evdev 即插即用 / 自适应 压力测试台
 *
 * ── 为什么不用 uinput ─────────────────────────────────────────
 *   InstaBox 内核未编译 uinput 模块（`/sys/class/misc/` 无 uinput，
 *   `mknod /dev/uinput c 10 223` 后 open 仍 ENODEV）⇒ 无法用内核造虚拟手柄。
 *   改走**编译期注入**：`#include evdev_gamepad.c` 直接用其 static 状态，把
 *   opendir/readdir/open/close/ioctl/read/fstat/time 全部打桩到一个虚拟设备表。
 *   好处：可精确控制 keycode 位图、事件队列、拔出时序；可断言到位级。
 *
 * ── 测什么（对应 R517/R518 的两个验收面）─────────────────────
 *   A. 自适应：随机 10 个 controller_db 条目 → 构造对应 keyb 的虚拟设备
 *      → 断言 match_prof 选中**正确**的那条 profile（vid/pid + 名字消歧）
 *   B. 键位正确：profile 里每个已映射的键 → 注入其索引对应的 keycode
 *      → 断言 g_key 产出**正确的 rkgame 位**；释放后**必须归零**
 *   C. 即插即用：拔出 → poll 必须检测到（fstat 失败）→ 插入下一台 → 接住
 *   D. 归属唯一（R518）：一台设备只占一个 slot；slot1 不得重复打开同一设备
 *
 * ── 三轮 × 10 手柄 ───────────────────────────────────────────
 *   固定种子 20261214/20261215/20261216 ⇒ 可复现。
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/input.h>

#define TEST_MAX_DEV 8
#define TEST_FD_BASE 100

/* ★ 必须在 include evdev_gamepad.c 之前定义：那个头只在自己内部定义这两个宏，
 *   而本文件的 vdev_t 结构体在它之前使用。数值与内核/evdev_gamepad.c 完全一致。 */
#ifndef LONG_BITS
#define LONG_BITS (sizeof(long) * 8u)
#endif
#ifndef BITS_TO_LONGS
#define BITS_TO_LONGS(nr) (((nr) + LONG_BITS - 1u) / LONG_BITS)
#endif

typedef struct {
    int present;
    char dent[32];                 /* readdir 返回的 d_name，如 "event0" */
    char name[128];
    unsigned short vid, pid;
    unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
    unsigned long long rdev;
    struct input_event q[128];
    int qh, qt;
} vdev_t;

static vdev_t g_vdev[TEST_MAX_DEV];
static int g_dir_iter;
static struct dirent g_de;
static int g_now;                  /* 可控时钟（秒），每次 +2 绕过 1s 退避 */
static int g_log_on;               /* 1 = 打印 evdev 内部日志 */

/* 统计 */
static int g_pass, g_fail;
static char g_failbuf[8192];

static void fail_note(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(g_failbuf);
    va_start(ap, fmt);
    vsnprintf(g_failbuf + n, sizeof(g_failbuf) - n, fmt, ap);
    va_end(ap);
    g_fail++;
}
static void pass_note(void) { g_pass++; }

/* ---------------- 打桩 ---------------- */
static DIR *t_opendir(const char *path) { (void)path; g_dir_iter = 0; return (DIR *)1; }
static int t_closedir(DIR *d) { (void)d; return 0; }
static struct dirent *t_readdir(DIR *d)
{
    (void)d;
    while (g_dir_iter < TEST_MAX_DEV) {
        int i = g_dir_iter++;
        if (!g_vdev[i].present) continue;
        memset(&g_de, 0, sizeof g_de);
        strncpy(g_de.d_name, g_vdev[i].dent, sizeof(g_de.d_name) - 1);
        return &g_de;
    }
    return NULL;
}

static int vdev_by_fd(int fd)
{
    int i = fd - TEST_FD_BASE;
    if (i < 0 || i >= TEST_MAX_DEV) return -1;
    if (!g_vdev[i].present) return -1;
    return i;
}

static int t_open(const char *path, int flags, ...)
{
    int i;
    (void)flags;
    for (i = 0; i < TEST_MAX_DEV; i++) {
        char full[64];
        if (!g_vdev[i].present) continue;
        snprintf(full, sizeof full, "/dev/input/%s", g_vdev[i].dent);
        if (!strcmp(full, path)) return TEST_FD_BASE + i;
    }
    errno = ENOENT;
    return -1;
}
static int t_close(int fd) { (void)fd; return 0; }

static int t_ioctl(int fd, unsigned long req, void *arg)
{
    int i = vdev_by_fd(fd);
    unsigned nr = _IOC_NR(req);
    size_t sz = _IOC_SIZE(req);
    if (i < 0) { errno = ENODEV; return -1; }
    if (_IOC_TYPE(req) != 'E') { errno = EINVAL; return -1; }
    /* EVIOCGBIT(EV_KEY/EV_ABS) */
    if (nr == (0x20u + EV_KEY)) {
        size_t n = sz < sizeof g_vdev[i].keyb ? sz : sizeof g_vdev[i].keyb;
        memset(arg, 0, sz);
        memcpy(arg, g_vdev[i].keyb, n);
        return 0;
    }
    if (nr == (0x20u + EV_ABS)) {
        size_t n = sz < sizeof g_vdev[i].absb ? sz : sizeof g_vdev[i].absb;
        memset(arg, 0, sz);
        memcpy(arg, g_vdev[i].absb, n);
        return 0;
    }
    /* EVIOCGNAME(len) */
    if (nr == 0x06) {
        memset(arg, 0, sz);
        strncpy((char *)arg, g_vdev[i].name, sz ? sz - 1 : 0);
        return 0;
    }
    /* EVIOCGID */
    if (nr == 0x02) {
        struct input_id *id = (struct input_id *)arg;
        memset(id, 0, sizeof *id);
        id->bustype = BUS_USB;
        id->vendor = g_vdev[i].vid;
        id->product = g_vdev[i].pid;
        id->version = 0x0111;
        return 0;
    }
    /* EVIOCGABS(abs) : 0x40 + abs */
    if (nr >= 0x40u && nr <= 0x7fU) {
        struct input_absinfo *ai = (struct input_absinfo *)arg;
        memset(ai, 0, sizeof *ai);
        if (nr - 0x40u == ABS_X || nr - 0x40u == ABS_Y) {
            ai->minimum = -32768;
            ai->maximum = 32767;
            ai->value = 0;
            ai->flat = 1024;
            ai->fuzz = 16;
        } else if (nr - 0x40u == ABS_HAT0X || nr - 0x40u == ABS_HAT0Y) {
            ai->minimum = -1;
            ai->maximum = 1;
            ai->value = 0;
            ai->flat = 0;
        }
        return 0;
    }
    return 0;
}

static ssize_t t_read(int fd, void *buf, size_t n)
{
    int i = vdev_by_fd(fd);
    if (i < 0) { errno = ENODEV; return -1; }
    if (n != sizeof(struct input_event)) { errno = EINVAL; return -1; }
    if (g_vdev[i].qh == g_vdev[i].qt) { errno = EAGAIN; return -1; }
    memcpy(buf, &g_vdev[i].q[g_vdev[i].qh], sizeof(struct input_event));
    g_vdev[i].qh = (g_vdev[i].qh + 1) % 128;
    return (ssize_t)sizeof(struct input_event);
}

static int t_fstat(int fd, struct stat *st)
{
    int i = vdev_by_fd(fd);
    if (i < 0) { errno = ENODEV; return -1; }
    memset(st, 0, sizeof *st);
    st->st_rdev = (dev_t)g_vdev[i].rdev;
    return 0;
}

static time_t t_time(time_t *p)
{
    g_now += 2;                 /* 每次 +2s：保证 g_backoff_until 总已过期 */
    if (p) *p = (time_t)g_now;
    return (time_t)g_now;
}

/* 让 evdev_gamepad.c 里的调用落到桩上 */
#define opendir  t_opendir
#define readdir  t_readdir
#define closedir t_closedir
#define open     t_open
#define close    t_close
#define ioctl    t_ioctl
#define read     t_read
#define fstat    t_fstat
#define time     t_time

/* RARCH_LOG：evdev 内部日志。按需静音，避免淹没测试输出。 */
void RARCH_LOG(char *fmt, ...)
{
    va_list ap;
    if (!g_log_on) return;
    fprintf(stderr, "      [evdev] ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

#include "../src/upgrade/evdev_gamepad.c"

/* ★ 立即撤销桩宏：evdev_gamepad.c 内部对 open/read/time 等的调用已在 include
 *   时被宏替换成 t_*（宏展开发生在预处理期，只作用于那一次文本展开）。
 *   若继续保留，本文件后续任何使用 `struct input_event.time`、
 *   `sizeof(ev->time)`、普通变量名 `time` 的地方都会被误替换。
 *   ⇒ include 之后立刻 #undef，桩只在 evdev_gamepad.c 的展开体内生效。 */
#undef opendir
#undef readdir
#undef closedir
#undef open
#undef close
#undef ioctl
#undef read
#undef fstat
#undef time

/* ---------------- 虚拟设备构造 ---------------- */

static void keyb_set(unsigned long *kb, int code) { kb[code / LONG_BITS] |= 1UL << (code % LONG_BITS); }
static void absb_set(unsigned long *ab, int code) { ab[code / LONG_BITS] |= 1UL << (code % LONG_BITS); }

/* 构造一台虚拟手柄：da = 设备序号（用于 rdev 唯一化）
 *
 * ★★★ R519f 关键修正 —— 索引语义必须**反向构造**：
 *   profile 的 `input_*_btn = "N"` 含义是"设备上**第 N 个被枚举到**的键"（按四段式顺序），
 *   不是"keycode 等于 BTN_MISC+N"。
 *
 *   首版错在：置位 BTN_MISC+21 就以为它是索引 21。实际四段枚举段② 从 BTN_MISC 起
 *   按 keycode 升序依次编号 ⇒ BTN_MISC+21 前面若没有任何置位键，它就是索引 **0**。
 *   （实测：0378:0003 profile 用索引 21..28，桩却只枚举出 11 项 ⇒ 全部"超出"。）
 *
 *   正确构造：先按**升序**算出 profile 需要哪些索引 {i0<i1<...}，
 *   然后在段② 内**依次填满** 0..max_index 的每一个位置：
 *   对每个位置 k，置位 keycode = BTN_MISC + k。这样升序枚举出来
 *   "第 k 个 = BTN_MISC+k"，索引语义完全自洽。
 *   同时补 BTN_SOUTH —— 但它若落在 0..max 区间会**插队**改变编号，
 *   故只在 max_index < 0x30 时补，且补在 max 之后（keycode 更大 ⇒ 编号更靠后，不干扰）。
 *
 *   这样构造出的设备与真实手柄等价：真实手柄的键，其 profile 索引恰好也按这个规则编号。
 */
static int vdev_add(int da, unsigned short vid, unsigned short pid, const char *name,
                    const int *need_idx, int need_n, int with_kbd_keys, int with_hat)
{
    vdev_t *v = &g_vdev[da];
    int i, max_idx = -1;
    memset(v, 0, sizeof *v);
    v->present = 1;
    snprintf(v->dent, sizeof v->dent, "event%d", da);
    strncpy(v->name, name, sizeof(v->name) - 1);
    v->vid = vid;
    v->pid = pid;
    v->rdev = 0x1000ULL + (unsigned long long)da;
    v->qh = v->qt = 0;
    for (i = 0; i < need_n; i++) if (need_idx[i] > max_idx) max_idx = need_idx[i];
    if (max_idx < 0) max_idx = 0;
    if (max_idx > 31) max_idx = 31;              /* g_btn_code[4][32] 上限 */
    /* 段② 连续填 0..max_idx：第 k 个枚举到的键 = BTN_MISC+k，索引语义自洽 */
    for (i = 0; i <= max_idx; i++) keyb_set(v->keyb, BTN_MISC + i);
    /* 设备识别必需 BTN_SOUTH(0x130)。它距 BTN_MISC 有 0x30 位：
     *   · 若 max_idx >= 0x30：它已在上面被填过（i 扫到 0x30）⇒ 无需再补；
     *   · 若 max_idx <  0x30：补上它，且它 keycode 更大 ⇒ 编号排在 max_idx 之后，不插队。 */
    keyb_set(v->keyb, BTN_SOUTH);
    /* 段①③④ 干扰键：模拟国产手柄报键盘键（R517 四段式缺陷的触发条件）。
     *   ★ 注意它们会让**整体编号前移**（段① 排最前）—— 这正是要测的场景：
     *     profile 索引按"设备真实枚举顺序"给出，索引语义不受干扰键影响，
     *     因为干扰键同样占用编号，但 profile 的索引也是按同一顺序定义的。
     *     故测试只断言"按下 profile 索引对应的键 → 得到正确位"，
     *     键的具体 keycode 由 build_btn_order 现场枚举决定，不预设。 */
    if (with_kbd_keys) {
        keyb_set(v->keyb, KEY_UP);   /* 103，段① */
        keyb_set(v->keyb, KEY_A);    /* 30， 段③ */
    }
    /* 绝对轴 */
    absb_set(v->absb, ABS_X);
    absb_set(v->absb, ABS_Y);
    if (with_hat) { absb_set(v->absb, ABS_HAT0X); absb_set(v->absb, ABS_HAT0Y); }
    return 0;
}

static void vdev_remove(int da)
{
    memset(&g_vdev[da], 0, sizeof g_vdev[da]);
}

static void vdev_ev(int da, unsigned short type, unsigned short code, int value)
{
    vdev_t *v = &g_vdev[da];
    int nq = (v->qt + 1) % 128;
    if (nq == v->qh) return;    /* 满 */
    {
        struct input_event *ev = &v->q[v->qt];
        ev->type = type;
        ev->code = code;
        ev->value = value;
        /* 桩宏已 #undef，此处 time 是真正的结构体字段（struct timeval） */
        ev->time.tv_sec = 0;
        ev->time.tv_usec = 0;
    }
    v->qt = nq;
}

/* 清空 evdev 全部状态（每台设备测试前重置） */
static void evdev_reset(void)
{
    int i;
    for (i = 0; i < 4; i++) {
        g_fd[i] = -1;
        g_owner_rdev[i] = 0;
        g_key[i] = 0;
        g_match[i] = NULL;
        g_btn_n[i] = 0;
        g_backoff_until[i] = 0;
        memset(g_btn_code[i], 0, sizeof g_btn_code[i]);
        memset(g_ax_cal[i], 0, sizeof g_ax_cal[i]);
        g_ax_cal[i][0][0] = -1;
        g_ax_cal[i][1][0] = -1;
    }
}

/* ---------------- db 查询（复刻 load_db 的解析，供测试侧拿 profile 索引） --------------- */
typedef struct {
    char vid[8], pid[8], name[128];
    int btn[12];
    int hat_up, hat_dn, hat_lf, hat_rt;
    int ax_up, ax_dn, ax_lf, ax_rt;
} db_row_t;

static int db_parse_line(const char *ln, db_row_t *r)
{
    char buf[1024];
    char *save = NULL, *tok;
    int i;
    if (!ln || ln[0] == '#' || ln[0] == '\n' || ln[0] == '\r') return -1;
    strncpy(buf, ln, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    memset(r, 0, sizeof *r);
    for (i = 0; i < 12; i++) r->btn[i] = -1;
    tok = strtok_r(buf, " \r\n", &save);
    if (!tok) return -1;
    strncpy(r->vid, tok, sizeof(r->vid) - 1);
    tok = strtok_r(NULL, " \r\n", &save);
    if (!tok) return -1;
    strncpy(r->pid, tok, sizeof(r->pid) - 1);
    tok = strtok_r(NULL, " \r\n", &save);
    if (!tok) return -1;
    {   /* 解码 %20 */
        size_t o = 0; const char *s = tok;
        while (*s && o + 1 < sizeof r->name) {
            if (s[0] == '%' && s[1] == '2' && s[2] == '0') { r->name[o++] = ' '; s += 3; }
            else if (s[0] == '%' && s[1] == '0' && s[2] == '9') { r->name[o++] = '\t'; s += 3; }
            else r->name[o++] = *s++;
        }
        r->name[o] = 0;
    }
    while ((tok = strtok_r(NULL, " \r\n", &save)) != NULL) {
        char *eq = strchr(tok, '=');
        int s;
        if (!eq) continue;
        *eq = 0;
        if (!strcmp(tok, "up")) { if (!strcmp(eq + 1, "h0up")) r->hat_up = 1; }
        else if (!strcmp(tok, "dn")) { if (!strcmp(eq + 1, "h0down")) r->hat_dn = 1; }
        else if (!strcmp(tok, "lf")) { if (!strcmp(eq + 1, "h0left")) r->hat_lf = 1; }
        else if (!strcmp(tok, "rt")) { if (!strcmp(eq + 1, "h0right")) r->hat_rt = 1; }
        else if (!strcmp(tok, "up_ax")) r->ax_up = atoi(eq + 1);
        else if (!strcmp(tok, "dn_ax")) r->ax_dn = atoi(eq + 1);
        else if (!strcmp(tok, "lf_ax")) r->ax_lf = atoi(eq + 1);
        else if (!strcmp(tok, "rt_ax")) r->ax_rt = atoi(eq + 1);
        else if ((s = key_slot(tok)) >= 0) r->btn[s] = atoi(eq + 1);
    }
    return 0;
}

/* profile 索引 → 期望的 rkgame 位 */
static unsigned int idx_to_bit(int i)
{
    switch (i) {
    case 0: return RK_A;      /* b  (South) */
    case 1: return RK_B;      /* a  (East)  */
    case 2: return RK_X;      /* y  (West)  */
    case 3: return RK_Y;      /* x  (North) */
    case 4: return RK_TL1;    /* l  */
    case 5: return RK_TR1;    /* r  */
    case 6: return RK_TL2;    /* l2 */
    case 7: return RK_TR2;    /* r2 */
    case 10: return RK_SELECT;
    case 11: return RK_START;
    default: return 0;        /* l3/r3 在 rkgame 位域里无对应 */
    }
}
static const char *idx_name(int i)
{
    static const char *n[] = { "b", "a", "y", "x", "l", "r", "l2", "r2", "l3", "r3", "sel", "st" };
    return (i >= 0 && i < 12) ? n[i] : "?";
}

/* ---------------- 单台手柄的完整验证 ---------------- */

/* 返回 0 = 全通过；>0 = 失败项数 */
static int test_one_device(db_row_t *row, int round, int seq, int with_kbd_keys)
{
    unsigned short vid = (unsigned short)strtoul(row->vid, NULL, 16);
    unsigned short pid = (unsigned short)strtoul(row->pid, NULL, 16);
    char tag[96];
    int i, fails_before = g_fail;
    int da = 0;

    snprintf(tag, sizeof tag, "R%d#%02d %s:%s", round, seq, row->vid, row->pid);

    /* 1) 插入：need_btn_n = profile 里用到的最大索引 + 1（真实手柄必然如此） */
    evdev_reset();
    memset(g_vdev, 0, sizeof g_vdev);
    {
        int need_idx[12], need_n = 0;
        for (i = 0; i < 12; i++)
            if (row->btn[i] >= 0) need_idx[need_n++] = row->btn[i];
        vdev_add(da, vid, pid, row->name, need_idx, need_n, with_kbd_keys, 1);
    }

    if (!cgm_evdev_ready(0)) {
        fail_note("  %s 插入后 slot0 未能打开\n", tag);
        return g_fail - fails_before;
    }

    /* 2) 自适应：必须匹配到 vid/pid 对应的 profile（名字或 (vid,pid) 命中） */
    {
        const cgm_prof *p = g_match[0];
        if (p == NULL) {
            fail_note("  %s 未匹配到任何 profile（预期 %s）\n", tag, row->name);
        } else if (p->vid != vid || p->pid != pid) {
            fail_note("  %s profile 错配：选中 %04x:%04x '%s'\n",
                      tag, p->vid, p->pid, p->name);
        } else {
            pass_note();
        }
    }

    /* 3) 归属唯一（R518）：slot1 不得打开同一台设备 */
    {
        int r1 = cgm_evdev_ready(1);
        if (r1) {
            fail_note("  %s 归属失败：同一设备被 slot1 也打开（一柄控两角色）\n", tag);
        } else {
            pass_note();
        }
    }

    /* 4) 键位逐项验证（按 profile 索引 → 反查 keycode → 注入 → 断言位） */
    for (i = 0; i < 12; i++) {
        unsigned int want = idx_to_bit(i);
        int idx = row->btn[i];
        int code, rc;
        if (idx < 0 || want == 0) continue;          /* 该键未映射，或 rkgame 无对应位 */
        if (idx >= g_btn_n[0]) {
            fail_note("  %s %s 索引 %d 超出设备按键数 %d\n", tag, idx_name(i), idx, g_btn_n[0]);
            continue;
        }
        code = g_btn_code[0][idx];
        /* 按下 */
        vdev_ev(da, EV_KEY, (unsigned short)code, 1);
        (void)cgm_evdev_poll(0);
        if ((g_key[0] & want) == 0) {
            fail_note("  %s %s(idx=%d,code=0x%x) 按下未置位 0x%04x（实=0x%04x）\n",
                      tag, idx_name(i), idx, code, want, g_key[0]);
        }
        /* 释放 */
        vdev_ev(da, EV_KEY, (unsigned short)code, 0);
        (void)cgm_evdev_poll(0);
        if ((g_key[0] & want) != 0) {
            fail_note("  %s %s(idx=%d,code=0x%x) 释放未清位（卡键 0x%04x）\n",
                      tag, idx_name(i), idx, code, g_key[0]);
        }
    }
    /* 只要所有键都没报 fail_note，就记 1 个 pass */
    if (g_fail == fails_before) pass_note();

    /* 5) 方向：hat 优先，否则轴 */
    if (row->hat_up || row->hat_dn || row->hat_lf || row->hat_rt) {
        vdev_ev(da, EV_ABS, ABS_HAT0Y, -1); (void)cgm_evdev_poll(0);
        if (g_key[0] & RK_UP) pass_note(); else fail_note("  %s hat UP 未生效\n", tag);
        vdev_ev(da, EV_ABS, ABS_HAT0Y, 0); (void)cgm_evdev_poll(0);
        if (!(g_key[0] & RK_UP)) pass_note(); else fail_note("  %s hat UP 回中未清\n", tag);
        vdev_ev(da, EV_ABS, ABS_HAT0X, 1); (void)cgm_evdev_poll(0);
        if (g_key[0] & RK_RIGHT) pass_note(); else fail_note("  %s hat RIGHT 未生效\n", tag);
        vdev_ev(da, EV_ABS, ABS_HAT0X, 0); (void)cgm_evdev_poll(0);
        if (!(g_key[0] & RK_RIGHT)) pass_note(); else fail_note("  %s hat RIGHT 回中未清\n", tag);
    } else if (row->ax_up || row->ax_dn || row->ax_lf || row->ax_rt) {
        if (row->ax_up) {
            vdev_ev(da, EV_ABS, ABS_Y, row->ax_up < 0 ? -20000 : 20000);
            (void)cgm_evdev_poll(0);
            if (g_key[0] & RK_UP) pass_note(); else fail_note("  %s 轴 UP 未生效\n", tag);
            vdev_ev(da, EV_ABS, ABS_Y, 0); (void)cgm_evdev_poll(0);
            if (!(g_key[0] & RK_UP)) pass_note(); else fail_note("  %s 轴 UP 回中未清\n", tag);
        }
        if (row->ax_rt) {
            vdev_ev(da, EV_ABS, ABS_X, row->ax_rt > 0 ? 20000 : -20000);
            (void)cgm_evdev_poll(0);
            if (g_key[0] & RK_RIGHT) pass_note(); else fail_note("  %s 轴 RIGHT 未生效\n", tag);
            vdev_ev(da, EV_ABS, ABS_X, 0); (void)cgm_evdev_poll(0);
            if (!(g_key[0] & RK_RIGHT)) pass_note(); else fail_note("  %s 轴 RIGHT 回中未清\n", tag);
        }
    }

    /* 6) 即插即用：拔出 → poll 必须检测到并清空 */
    vdev_remove(da);
    (void)cgm_evdev_poll(0);
    if (g_fd[0] == -1) pass_note();
    else fail_note("  %s 拔出后 fd 未释放（g_fd[0]=%d）\n", tag, g_fd[0]);
    if (g_owner_rdev[0] == 0) pass_note();
    else fail_note("  %s 拔出后归属未清（rdev=%llx）\n", tag, g_owner_rdev[0]);
    if (g_key[0] == 0) pass_note();
    else fail_note("  %s 拔出后按键未清（0x%04x）\n", tag, g_key[0]);

    return g_fail - fails_before;
}

/* ---------------- 主流程 ---------------- */

int main(int argc, char **argv)
{
    const char *db = "controller_db.txt";
    int rounds = 3, per = 10;
    int round, seq;
    unsigned seeds[3] = { 20261214u, 20261215u, 20261216u };
    db_row_t *all = NULL;
    int nall = 0, cap = 0;
    FILE *f;
    char line[1024];

    if (argc > 1) db = argv[1];
    if (argc > 2) rounds = atoi(argv[2]);
    if (argc > 3) per = atoi(argv[3]);
    if (argc > 4) g_log_on = atoi(argv[4]);

    f = fopen(db, "r");
    if (!f) { fprintf(stderr, "FATAL: 打不开 %s\n", db); return 2; }
    while (fgets(line, sizeof line, f)) {
        db_row_t r;
        if (db_parse_line(line, &r) != 0) continue;
        if (!strcmp(r.vid, "----") || !strcmp(r.vid, "0000")) continue;
        if (nall == cap) {
            cap = cap ? cap * 2 : 512;
            all = (db_row_t *)realloc(all, sizeof(db_row_t) * (size_t)cap);
        }
        all[nall++] = r;
    }
    fclose(f);
    printf("== controller_db: %d 条可用 profile (%s) ==\n", nall, db);

    /* 让 evdev 的 load_db 走同一份文件 */
    setenv("CGM_CTRL_DB", db, 1);

    printf("== 三轮 x 每轮 %d 台手柄（固定种子，可复现）==\n\n", per);

    for (round = 1; round <= rounds; round++) {
        unsigned seed = (round - 1) < 3 ? seeds[round - 1] : (unsigned)(20261214u + round);
        int picked[64];
        int k;
        /* 确定性打乱：Fisher-Yates with LCG */
        {
            int *idx = (int *)malloc(sizeof(int) * (size_t)nall);
            unsigned st = seed;
            for (k = 0; k < nall; k++) idx[k] = k;
            for (k = nall - 1; k > 0; k--) {
                int j;
                st = st * 1103515245u + 12345u;
                j = (int)((st >> 8) % (unsigned)(k + 1));
                { int t = idx[k]; idx[k] = idx[j]; idx[j] = t; }
            }
            for (k = 0; k < per && k < nall; k++) picked[k] = idx[k];
            free(idx);
        }
        printf("──────── 第 %d 轮 (seed=%u) ────────\n", round, seed);
        for (seq = 1; seq <= per && seq <= nall; seq++) {
            db_row_t *r = &all[picked[seq - 1]];
            int before_fail = g_fail, before_pass = g_pass;
            /* 每 3 台里安排 1 台带键盘键（模拟国产手柄报 KEY_*，验证四段式枚举） */
            int with_kbd = ((seq % 3) == 0);
            test_one_device(r, round, seq, with_kbd);
            printf("  %s %-24.24s vid:pid=%s:%s%s  断言 %d 通过 / %d 失败\n",
                   (g_fail == before_fail) ? "✅" : "❌",
                   r->name[0] ? r->name : "(无名)",
                   r->vid, r->pid,
                   with_kbd ? "  [含KEY_*干扰]" : "",
                   g_pass - before_pass, g_fail - before_fail);
        }
        printf("\n");
    }

    printf("════════════════════════════════════════\n");
    printf("总计：断言 %d 通过 / %d 失败\n", g_pass, g_fail);
    if (g_fail) {
        printf("\n---- 失败明细 ----\n%s\n", g_failbuf);
        printf("\n*** FAIL ***\n");
        return 1;
    }
    printf("\n*** ALL PASS ***\n");
    return 0;
}
