/* ============================================================
 * evdev_gamepad.c —— 目的 2 升级②：evdev 自适应手柄
 *
 * ── 架构（R572 四轴重写，取代此前逐症状补丁形态）────────────────
 *
 *   轴1 设备身份归一（logical pad）：
 *     热插拔事件到达后，用 sysfs `/sys/class/input/<name>` 的 readlink
 *     解析为 /sys/devices 下的真实目标路径，向上按 `subsystem` 链接值找 `hid`
 *     父设备目录（kernel sysfs-rules：必须解析符号链接为真实目标、按 subsystem
 *     值找父设备，不得把 .. 暴露的相对路径当路径）。同一 hid 父目录下的多个
 *     eventN（一个物理手柄被 HID 拆成多个接口）合并为**一个 logical pad**；
 *     归属以 logical pad 为准（与 RetroArch udev_find_members 同语义，
 *     官方原文见 build/_ra/udev_joypad.c）。
 *
 *   轴2 事件驱动的单一消费者：
 *     inotify 只在 slot0 每帧排空一次（cgm_evdev_poll）；每个 epoch 批次**全局
 *     广播一次**输入拓扑变化，各 slot 据此统一走发现+分配，不再各自触发扫描。
 *
 *   轴3 槽位分配状态机：
 *     IDLE -> ALLOC -> OPEN -> CALIBRATE -> READY；移除 -> RELEASE -> IDLE。
 *     同一 logical pad 只归一个 slot；空闲 slot 按主 eventN 升序抢占；
 *     移除经 fstat rdev / read ENODEV / 连续空读三路检测后释放归属。
 *
 *   轴4 能力->映射自适应 + 统一状态同步：
 *     CALIBRATE 重算键序/轴序，与命中 profile 做能力对齐校验（键数、轴数、
 *     hat 存在性），不匹配按三级降级（profile / profile+能力兜底 / 纯兜底映射）。
 *     任何拓扑/能力变化或 SYN_DROPPED 后统一走 pad_sync() 重读内核当前态
 *     （EVIOCGKEY + 全部 dense 轴 + hat EVIOCGABS），不再各自维护。
 *
 *   依据（联网核对原文）：
 *     · kernel docs admin-guide/sysfs-rules.html：解析 symlink 为真实目标；
 *       按 subsystem 值向上找父设备；不依赖 .. 暴露的相对路径。
 *     · RetroArch input/drivers_joypad/udev_joypad.c udev_find_members：
 *       udev_device_get_parent_with_subsystem_devtype(dev,"hid",NULL)，
 *       再枚举该 hid 下的 input/hidraw 成员合并为一个 pad。
 *     · kernel drivers/input/evdev.c：设备移除时已打开 fd read 返回 -ENODEV。
 *
 *   数据格式（controller_db.txt = RetroArch 官方 autoconfig 全量表）：
 *     vid pid name key=idx... up=h0up|idx dn=... up_ax=±N l2_ax=±N
 *     官方 autoconfig 语义：N 是按键**序号**（keycode 升序枚举位次）；
 *     轴 N 是 dense 序号（跳过 hat 的 ABS_MISC 升序位次）。
 *
 *   RetroPad -> rkgame 位域（buttontoi.c 逐位核对）：
 *     b->A(0x2000) a->B(0x4000) y->X(0x1000) x->Y(0x8000)
 *     l->TL1(0x400) r->TR1(0x800) l2->TL2(0x100) r2->TR2(0x200)
 *     sel->0x1 st->0x8 up/dn/lf/rt -> 0x10/0x40/0x80/0x20
 * ============================================================ */
#include "cgm_upgrade.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <linux/input.h>
#include <time.h>

/* 诊断探针：仅 -DCGM_DIAG_TRACE_INPUT 下编译；交付版零成本。 */
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);
#define CGM_EV_TRACE(code, val) cgm_probe_io('E', (unsigned)(code), (unsigned)(val))
#else
#define CGM_EV_TRACE(code, val) ((void)0)
#endif
#define CGM_EV_SCAN        0x01u   /* 发起一次发现/分配扫描；val = slot */
#define CGM_EV_SKIP_BACKOFF 0x02u /* 无变化跳过；val = slot */
#define CGM_EV_RESCAN      0x03u   /* 检测到拓扑变化 ⇒ 重扫；val = slot */
#define CGM_EV_NOT_PAD     0x04u   /* 节点不是手柄；val = event 序号 */
#define CGM_EV_OWNED       0x05u   /* pad 已被别的 slot 持有；val = (owner<<8)|event序号 */
#define CGM_EV_OPENED      0x06u   /* 已打开；val = (slot<<16)|(event序号<<8)|btn_n */
#define CGM_EV_NOFREE      0x07u   /* 扫描完本 slot 无 pad；val = slot */
#define CGM_EV_REMOVED     0x08u   /* pad 被拔；val = slot */
#define CGM_EV_VER         0x09u   /* 打开时的 id.version */
#define CGM_EV_DROPPED     0x0au   /* SYN_DROPPED 并 pad_sync */
#define CGM_EV_DRAINED     0x0bu   /* 本次 poll 排空事件数 */
#define CGM_EV_VIDPID      0x0cu   /* vid:pid */
#define CGM_EV_PROFILE     0x0du   /* 命中 profile 下标（兜底 = 0xffff） */
#define CGM_EV_DBCOUNT     0x0eu   /* db 载入条数 */
#define CGM_EV_HOTPLUG_EPOCH 0x0fu /* inotify 事件批次 => epoch++ */
#define CGM_EV_PAD_MERGE   0x10u   /* logical pad 合并事件节点数 */
/* ★ R576：DIAG 事件内容记录 —— 真机可见流过的事件（type/code/value），
 *   用于定位"事件流入但位域不更新"的映射层问题。仅 diag 构建启用。 */
#define CGM_EV_KEYEVENT    0x11u   /* 读到的输入事件；val = (type<<16)|(code<<8)|(value&0xff) */

#ifndef LONG_BITS
#define LONG_BITS (sizeof(long) * 8u)
#endif
#ifndef BITS_TO_LONGS
#define BITS_TO_LONGS(nr) (((nr) + LONG_BITS - 1u) / LONG_BITS)
#endif

#define CGM_DB_PATH_CANDIDATES \
    "/sdcard/cubegm/controller_db.txt", \
    "/mnt/sdcard/cubegm/controller_db.txt"
#define CGM_MAX_PROF  640
#define CGM_NAME_MAX  96
#define CGM_MAX_BTN  64
#define CGM_AX_N 32

#define RK_SELECT 0x0001u
#define RK_START  0x0008u
#define RK_UP     0x0010u
#define RK_RIGHT  0x0020u
#define RK_DOWN   0x0040u
#define RK_LEFT   0x0080u
#define RK_TL2    0x0100u
#define RK_TR2    0x0200u
#define RK_TL1    0x0400u
#define RK_TR1    0x0800u
#define RK_X      0x1000u
#define RK_A      0x2000u
#define RK_B      0x4000u
#define RK_Y      0x8000u

typedef struct {
    unsigned short vid, pid;
    char  name[CGM_NAME_MAX];
    int   btn[12];
    int   hat_up, hat_dn, hat_lf, hat_rt;
    int   ax_up, ax_dn, ax_lf, ax_rt;
    int   btn_up, btn_dn, btn_lf, btn_rt;
    int   ax_l2, ax_r2;
} cgm_prof;

/* ---------------- logical pad 与槽位状态机 ---------------- */
enum { ST_IDLE = 0, ST_ALLOC, ST_OPEN, ST_CALIBRATE, ST_READY, ST_RELEASE };

#define CGM_PAD_MAX_MEMBERS 4

typedef struct {
    char   evname[16];
    /* ★ R578（方向性修正，遵从 kernel.org input 官方语义）：/dev/input/eventN
     *   是**独立的 evdev 客户端**，事件按 input 接口独立投递。一个 HID 物理设备
     *   被内核拆成多个 input 接口（56 号真机：0003:0810:0001.0001 → input1+
     *   input2，轴/按键分属不同接口）时，必须打开**全部**成员接口才能拿到完整
     *   输入。旧实现合并时只 members++ 计数、不保存成员节点名 ⇒ slot 只开主
     *   fd，第二个接口的按键事件永远读不到（56 号 EV_KEY=0 而 EV_ABS=8 的根因，
     *   且 QEMU uinput 单接口装置无法复现 ⇒ 门禁全绿真机失效）。
     *   保存全部成员节点名，slot 打开全部成员 fd。 */
    char   members_list[CGM_PAD_MAX_MEMBERS][16];
    int    members;
    char   hid_devpath[160];
    char   devpath[128];
    unsigned long long rdev;
    unsigned short vid, pid, ver;
    char   name[256];
} pad_t;

typedef struct {
    int   ax_code[CGM_AX_N];
    int   ax_n;
    int   cal[CGM_AX_N][2];
    unsigned char dense[64];
} axis_map_t;

typedef struct {
    int   slot;
    int   state;
    int   fd;
    pad_t pad;
    axis_map_t axis;
    int  *btn_code;
    int   btn_n;
    int   aligned;
    const cgm_prof *match;
    unsigned int key;
    /* ★ R576（55号方向性重构）：keycode→RK 位直接映射表。
     *   旧映射依赖"profile 按键序号 → 设备键序位次 → keycode"的间接链，
     *   真机设备 keycode 与 profile 假设不符时静默失败（55号：事件流入但位域恒0）。
     *   现 CALIBRATE 时扫描设备实际 keycode，按 profile 语义直接建立
     *   keycode→RK 位表，ev_apply 查表即可，不依赖序号位次。 */
    unsigned int rk_by_keycode[1024];   /* ★ R576：keycode 最大到 BTN_TRIGGER_HAPPY(0x2c0=704)，256 越界 */
    struct input_event pending;
    int   has_pending;
    /* ★ R577（按 kernel.org event-codes.html 官方语义）：SYN_DROPPED 丢弃状态
     *   必须跨 read() 持久保持。官方原文："Client should ignore all events
     *   up to and including next SYN_REPORT event and query the device (using
     *   EVIOCG* ioctls) to obtain its current state."
     *   旧实现用局部变量 dropped，跨 batch 丢失 ⇒ 要么漏掉 EVIOCG* 重同步
     *   （SYN_REPORT 同批时），要么在 SYN_REPORT 之前错误重同步（DROPPED
     *   在批尾时）。现提升为 slot 级状态：SYN_DROPPED 置位，遇 SYN_REPORT
     *   清零并立即 pad_sync（EVIOCGKEY/EVIOCGABS 查询当前态）。 */
    int   dropped;
    /* ★ R578：logical pad 的全部成员接口 fd。mfd[0] = 主 fd（= fd 字段）。
     *   事件按 input 接口独立投递（官方语义），poll 必须排空全部成员 fd 的
     *   事件流，pad_sync 必须对全部成员 fd 查 EVIOCG*，否则另一接口上的
     *   按键/轴事件永远丢失（56 号真机根因）。 */
    int   mfd[CGM_PAD_MAX_MEMBERS];
    int   mfd_n;
    /* ★ R578b：上一轮 EVIOCGKEY 合成的内核态位域（diff 兜底用）。
     *   pad_sync 改为 diff 合并模式：事件流负责瞬态（press/release 快速
     *   跳变），EVIOCG* 只修正"事件流错过"的状态变化（新按下置位、已释放
     *   清位），不清零重建 —— 首版每帧清零重建把同帧内的瞬态按键抹掉
     *   （QEMU 门禁位域恒 0、SRAM 注入无效，实测复现）。 */
    unsigned int sync_key;
} slot_t;

static cgm_prof *g_prof;
static int      g_prof_n;
static int      g_db_loaded;
static pad_t   g_pads[8];
static int     g_pad_n;
static slot_t  g_slots[4];
static int     g_zero_cnt[4];

static int     g_inotify_fd = -1;
static int     g_inotify_wd = -1;
static unsigned g_hotplug_epoch = 0;
static unsigned g_discovered_epoch = 0;
static int     g_skip_logged[4];
static time_t  g_last_recheck = 0;   /* 无可用 pad 时的有界兜底重发现（<=1 次/秒，非每帧） */

/* ---------------- db ---------------- */
static unsigned short hex4(const char *s)
{
    unsigned v = 0; int i;
    if (s == NULL) return 0;
    for (i = 0; i < 4 && s[i]; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    return (unsigned short)v;
}

static void dec_name(const char *src, char *dst, size_t cap)
{
    size_t o = 0;
    while (*src && o + 1 < cap) {
        if (src[0] == '%' && src[1] == '2' && src[2] == '0') { dst[o++] = ' '; src += 3; }
        else if (src[0] == '%' && src[1] == '0' && src[2] == '9') { dst[o++] = '\t'; src += 3; }
        else dst[o++] = *src++;
    }
    dst[o] = 0;
}

static int key_slot(const char *k)
{
    if (!strcmp(k, "b")) return 0;
    if (!strcmp(k, "a")) return 1;
    if (!strcmp(k, "y")) return 2;
    if (!strcmp(k, "x")) return 3;
    if (!strcmp(k, "l")) return 4;
    if (!strcmp(k, "r")) return 5;
    if (!strcmp(k, "l2")) return 6;
    if (!strcmp(k, "r2")) return 7;
    if (!strcmp(k, "l3")) return 8;
    if (!strcmp(k, "r3")) return 9;
    if (!strcmp(k, "sel")) return 10;
    if (!strcmp(k, "st")) return 11;
    return -1;
}

static int cgm_ax_enc(const char *txt)
{
    int v = atoi(txt);
    if (txt == NULL || txt[0] == 0) return 0;
    if (txt[0] == '-') return (v == 0) ? -1 : v - 1;
    if (txt[0] == '+') return (v == 0) ? 1 : v + 1;
    return v > 0 ? v + 1 : 0;
}

static const char *db_path_resolve(void)
{
    const char *env = getenv("CGM_CTRL_DB");
    const char *cands[] = { CGM_DB_PATH_CANDIDATES, NULL };
    int i;
    if (env && env[0]) return env;
    for (i = 0; cands[i]; i++) {
        FILE *probe = fopen(cands[i], "r");
        if (probe) { fclose(probe); return cands[i]; }
    }
    return NULL;
}

static int load_db(const char *path)
{
    FILE *f; char line[512]; int n = 0; const char *p = path ? path : db_path_resolve();
    if (g_db_loaded) return g_prof_n;
    g_db_loaded = 1;
    if (p == NULL) { RARCH_LOG("[evdev] db 无候选路径可用（将只用兜底映射）\n"); return 0; }
    f = fopen(p, "r");
    if (f == NULL) { RARCH_LOG("[evdev] db 打开失败 %s（将只用兜底映射）\n", p); return 0; }
    g_prof = (cgm_prof *)malloc(sizeof(cgm_prof) * CGM_MAX_PROF);
    if (g_prof == NULL) { RARCH_LOG("[evdev] profile 表分配失败（将只用兜底映射）\n"); fclose(f); return 0; }
    while (fgets(line, sizeof line, f) && n < CGM_MAX_PROF) {
        char *save = NULL, *tok;
        cgm_prof *pr = &g_prof[n];
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        memset(pr, 0, sizeof *pr);
        for (int i = 0; i < 12; i++) pr->btn[i] = -1;
        pr->btn_up = pr->btn_dn = pr->btn_lf = pr->btn_rt = -1;
        tok = strtok_r(line, " \r\n", &save);
        if (tok == NULL) continue;
        pr->vid = hex4(tok);
        tok = strtok_r(NULL, " \r\n", &save);
        if (tok == NULL) continue;
        pr->pid = hex4(tok);
        tok = strtok_r(NULL, " \r\n", &save);
        if (tok == NULL) continue;
        dec_name(tok, pr->name, sizeof pr->name);
        while ((tok = strtok_r(NULL, " \r\n", &save)) != NULL) {
            char *eq = strchr(tok, '=');
            int s;
            if (eq == NULL) continue;
            *eq = 0;
            if (!strcmp(tok, "up")) {
                if (!strcmp(eq + 1, "h0up")) pr->hat_up = 1;
                else if (atoi(eq + 1) > 0) pr->btn_up = atoi(eq + 1);
            } else if (!strcmp(tok, "dn")) {
                if (!strcmp(eq + 1, "h0down")) pr->hat_dn = 1;
                else if (atoi(eq + 1) > 0) pr->btn_dn = atoi(eq + 1);
            } else if (!strcmp(tok, "lf")) {
                if (!strcmp(eq + 1, "h0left")) pr->hat_lf = 1;
                else if (atoi(eq + 1) > 0) pr->btn_lf = atoi(eq + 1);
            } else if (!strcmp(tok, "rt")) {
                if (!strcmp(eq + 1, "h0right")) pr->hat_rt = 1;
                else if (atoi(eq + 1) > 0) pr->btn_rt = atoi(eq + 1);
            } else if (!strcmp(tok, "l2_ax")) pr->ax_l2 = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "r2_ax")) pr->ax_r2 = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "up_ax")) pr->ax_up = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "dn_ax")) pr->ax_dn = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "lf_ax")) pr->ax_lf = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "rt_ax")) pr->ax_rt = cgm_ax_enc(eq + 1);
            else if ((s = key_slot(tok)) >= 0) pr->btn[s] = atoi(eq + 1);
        }
        n++;
    }
    fclose(f);
    g_prof_n = n;
    RARCH_LOG("[evdev] db 载入 %d 条 profile <- %s\n", n, p);
    CGM_EV_TRACE(CGM_EV_DBCOUNT, (unsigned)n);
    return n;
}

/* ---------------- 能力位 ---------------- */
static int has_bit(const unsigned long *bits, int b)
{
    return (int)((bits[b / (int)LONG_BITS] >> (b % (int)LONG_BITS)) & 1UL);
}

static int build_btn_order(const unsigned long *keyb, int *out, int cap)
{
    int i, k = 0;
    for (i = KEY_UP; i <= KEY_DOWN && k < cap; i++)
        if (has_bit(keyb, i)) out[k++] = i;
    for (i = BTN_MISC; i < KEY_MAX && k < cap; i++)
        if (has_bit(keyb, i)) out[k++] = i;
    for (i = 0; i < KEY_UP && k < cap; i++)
        if (has_bit(keyb, i)) out[k++] = i;
    for (i = KEY_DOWN + 1; i < BTN_MISC && k < cap; i++)
        if (has_bit(keyb, i)) out[k++] = i;
    return k;
}

/* ★ R578：append=0 重置后枚举；append=1 在已有轴列表后追加（按 ax_code 去重）。
 *   轴按 input 接口独立注册（官方语义），logical pad 的轴可能分属多个成员 fd。 */
static int build_axis_order(int fd, const unsigned long *absb, axis_map_t *am, int append)
{
    int i, k;
    if (!append) {
        memset(am, 0, sizeof *am);
        for (i = 0; i < (int)sizeof am->dense; i++) am->dense[i] = 255u;
    }
    k = am->ax_n;
    for (i = 0; i < ABS_MISC && k < CGM_AX_N; i++) {
        struct input_absinfo ai;
        if (i == ABS_HAT0X) { i = ABS_HAT3Y; continue; }
        if (!has_bit(absb, i)) continue;
        if (i < (int)sizeof am->dense && am->dense[i] != 255u) continue; /* 已收录（别的成员接口） */
        if (ioctl(fd, EVIOCGABS(i), &ai) < 0) continue;
        if (ai.maximum <= ai.minimum) continue;
        am->ax_code[k] = i;
        if (i < (int)sizeof am->dense) am->dense[i] = (unsigned char)k;
        am->cal[k][0] = (ai.minimum + ai.maximum) / 2;
        { int rf = (ai.maximum - ai.minimum) / 32;
          am->cal[k][1] = ai.flat > rf ? ai.flat : rf; }
        k++;
    }
    am->ax_n = k;
    return k;
}

static int axis_dense(const axis_map_t *am, unsigned short code)
{
    if (code >= (unsigned)sizeof am->dense) return -1;
    return (am->dense[code] == 255u) ? -1 : (int)am->dense[code];
}

static int is_gamepad(const unsigned long *keyb, const unsigned long *absb)
{
    if (has_bit(keyb, BTN_JOYSTICK)) return 1;
    if (has_bit(keyb, BTN_GAMEPAD)) return 1;
    if (has_bit(keyb, BTN_TRIGGER_HAPPY)) return 1;
    if (has_bit(absb, ABS_X)) return 1;
    if (has_bit(absb, ABS_WHEEL)) return 1;
    if (has_bit(absb, ABS_THROTTLE)) return 1;
    return 0;
}

int cgm_evdev_init(int slot)
{
    if (slot < 0 || slot > 3) return -1;
    load_db(db_path_resolve());
    return 0;
}

static const cgm_prof *match_prof(unsigned short vid, unsigned short pid, const char *name)
{
    int i, best = -1, best_score = 0;
    int has_name = (name && name[0]);
    for (i = 0; i < g_prof_n; i++) {
        const cgm_prof *p = &g_prof[i];
        int score = 0;
        if (vid && pid && p->vid == vid && p->pid == pid) score += 30;
        if (has_name && p->name[0] && !strcmp(name, p->name)) score += 20;
        if (score > best_score) { best_score = score; best = i; }
    }
    if (best >= 0 && best_score >= 20) return &g_prof[best];
    if (has_name)
        for (i = 0; i < g_prof_n; i++)
            if (g_prof[i].name[0] && strstr(name, g_prof[i].name)) return &g_prof[i];
    return NULL;
}

/* ---------------- 轴1：sysfs hid 父设备解析与 logical pad 归一 ---------------- */
static int input_hid_parent(const char *sysname, char *out, size_t cap)
{
    char link[512], real[512], dir[512], full[512];
    ssize_t n;
    snprintf(link, sizeof link, "/sys/class/input/%s", sysname);
    n = readlink(link, real, sizeof real - 1);
    if (n <= 0) return -1;
    real[n] = 0;
    /* readlink 返回相对路径（如 ../../devices/...），起点是 /sys/class/input。
     * 拼接为绝对路径后用 realpath 解析（必须用独立缓冲区，禁止源目标同缓冲自引用）。 */
    snprintf(full, sizeof full, "/sys/class/input/%s", real);
    if (realpath(full, dir) == NULL) return -1;
    {
        size_t len = strlen(dir);
        while (len > 1) {
            /* ★ R578（56 号真机根因 #4）：sub 缓冲区原为 64 字节。真机 USB HID 的
             *   sysfs 路径（/sys/devices/platform/10180000.usb/usb1/1-1/1-1:1.0/
             *   0003:0810:0001.0001/input/input1/subsystem）长 94 字节 > 64，
             *   snprintf 截断成 63 字节的错误路径 ⇒ readlink 恒 ret=-1 ⇒ hid 父
             *   解析恒失败 ⇒ 同一 HID 设备的多个接口不合并 ⇒ 成员接口的按键
             *   事件永远读不到（56 号 EV_KEY=0 而 EV_ABS=8 的直接根因；键盘
             *   event0 路径短 46 字节 < 64 所以成功，形成"键盘能解析手柄不能"的
             *   假象）。56 号日志中 readlink 记录的截断路径
             *   "/sys/devices/.../1-1:1.0/0003:0810:0"（恰 63 字节）即铁证。
             *   与 dir/link 同容量（512），消除截断。 */
            char sub[512];
            ssize_t sn;
            size_t p = len;
            while (p > 1 && dir[p - 1] == '/') p--;
            len = p;
            if (len <= 1) break;
            while (len > 1 && dir[len - 1] != '/') len--;
            { size_t start = len; while (start > 1 && dir[start - 1] == '/') start--; len = start; }
            snprintf(sub, sizeof sub, "%.*s/subsystem", (int)(len - (dir[len - 1] == '/' ? 1 : 0)), dir);
            sn = readlink(sub, link, sizeof link - 1);
            if (sn > 0) {
                link[sn] = 0;
                { size_t l = strlen(link);
                  while (l > 1 && link[l - 1] == '/') l--;
                  while (l > 1 && link[l - 1] != '/') l--;
                  while (l > 1 && link[l - 1] == '/') l--;
                  if (l >= 4 && !strcmp(link + l, "/hid")) {
                      dir[len] = 0;
                      snprintf(out, cap, "%s", dir);
                      return 0;
                  } }
            }
        }
    }
    return -1;
}

static int input_list_events_sysfs(char names[][16], char hids[][160], int maxn)
{
    DIR *d = opendir("/sys/class/input");
    struct dirent *e;
    int n = 0, i, j;
    char tn[16][16], th[16][160];
    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL && n < maxn) {
        const char *s = e->d_name;
        if (strncmp(s, "event", 5) != 0) continue;
        if (s[5] < '0' || s[5] > '9') continue;
        snprintf(tn[n], 16, "%s", s);
        if (input_hid_parent(s, th[n], 160) < 0) th[n][0] = 0;
        n++;
    }
    closedir(d);
    for (i = 1; i < n; i++) {
        char tw[16], tth[160];
        int key = atoi(tn[i] + 5);
        memcpy(tw, tn[i], 16); memcpy(tth, th[i], 160);
        j = i - 1;
        while (j >= 0 && atoi(tn[j] + 5) > key) {
            memcpy(tn[j + 1], tn[j], 16);
            memcpy(th[j + 1], th[j], 160);
            j--;
        }
        memcpy(tn[j + 1], tw, 16);
        memcpy(th[j + 1], tth, 160);
    }
    for (i = 0; i < n; i++) {
        memcpy(names[i], tn[i], 16);
        memcpy(hids[i], th[i], 160);
    }
    return n;
}

static void pad_discover(void)
{
    char names[16][16], hids[16][160];
    int nev = input_list_events_sysfs(names, hids, 16);
    g_pad_n = 0;
    if (nev < 0) { RARCH_LOG("[evdev] /sys/class/input 打不开\n"); return; }
    for (int i = 0; i < nev && g_pad_n < 8; i++) {
        /* ★ R573（53 号真机「P1 完全无反应」根因，根治）：能力判定前置到发现阶段。
         *   真机 /dev/input 的 event0 通常是键盘/触摸板（非手柄）。R572 重写丢失了
         *   is_gamepad 过滤 ⇒ 非手柄节点按 eventN 升序抢占 slot0，真手柄落到后面槽位
         *   ⇒ 53 号 K a(slot0/P1) 恒 0、k a(slot2) 有按键（手柄落 slot2）。
         *   此处在纳入 logical pad 前，对每个 eventN 打开读 EVIOCGBIT 做 is_gamepad
         *   判定，非手柄直接跳过，不参与合并与分配。仅在拓扑变化时执行（事件驱动，
         *   非每帧），开销可接受。 */
        {
            char pth[128];
            int tfd;
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
            snprintf(pth, sizeof pth, "/dev/input/%s", names[i]);
            tfd = open(pth, O_RDONLY | O_NONBLOCK);
            if (tfd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            memset(absb, 0, sizeof absb);
            ioctl(tfd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb);
            ioctl(tfd, EVIOCGBIT(EV_ABS, sizeof absb), absb);
            close(tfd);
            if (!is_gamepad(keyb, absb)) {
                CGM_EV_TRACE(CGM_EV_NOT_PAD, (unsigned)atoi(names[i] + 5));
                continue;   /* 非手柄：不纳入 pad，不占槽 */
            }
        }
        int merged = 1;
        for (int p = 0; p < g_pad_n; p++) {
            /* 仅当 hid 父路径非空且相等才合并（同一物理设备被 HID 拆成多接口）。
             * 无 hid 父（QEMU uinput、平台设备）时 hid 路径为空 ⇒ 不合并，
             * 各 eventN 视为独立 pad，避免把多个设备误并成一个。 */
            if (hids[i][0] != 0 && !strcmp(g_pads[p].hid_devpath, hids[i])) {
                /* ★ R578：保存全部成员节点名（旧实现只 members++，成员节点名
                 *   丢失 ⇒ slot 只开主 fd，其余接口的事件永远读不到）。 */
                if (g_pads[p].members < CGM_PAD_MAX_MEMBERS)
                    snprintf(g_pads[p].members_list[g_pads[p].members],
                             sizeof g_pads[p].members_list[0], "%s", names[i]);
                g_pads[p].members++;
                merged = 0;
                break;
            }
        }
        if (merged) {
            pad_t *pd = &g_pads[g_pad_n++];
            memset(pd, 0, sizeof *pd);
            snprintf(pd->evname, sizeof pd->evname, "%s", names[i]);
            snprintf(pd->members_list[0], sizeof pd->members_list[0], "%s", names[i]);
            snprintf(pd->hid_devpath, sizeof pd->hid_devpath, "%s", hids[i]);
            snprintf(pd->devpath, sizeof pd->devpath, "/dev/input/%s", names[i]);
            pd->members = 1;
        }
    }
}

/* ---------------- 轴2：单一消费者 ---------------- */
static void hotplug_ensure(void)
{
    if (g_inotify_fd < 0) {
        g_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (g_inotify_fd < 0) {
            static int logged;
            if (!logged) { logged = 1; RARCH_LOG("[evdev] inotify 初始化失败 errno=%d\n", errno); }
            return;
        }
    }
    if (g_inotify_wd < 0) {
        g_inotify_wd = inotify_add_watch(g_inotify_fd, "/dev/input",
                                         IN_CREATE | IN_DELETE | IN_ATTRIB
                                         | IN_MOVED_FROM | IN_MOVED_TO);
    }
}

static void hotplug_drain(void)
{
    char buf[4096] __attribute__((aligned(8)));
    ssize_t n;
    if (g_inotify_fd < 0) return;
    for (;;) {
        n = read(g_inotify_fd, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        {
            ssize_t off = 0;
            while (off + (ssize_t)sizeof(struct inotify_event) <= n) {
                const struct inotify_event *ie = (const struct inotify_event *)(buf + off);
                if (ie->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT))
                    g_inotify_wd = -1;
                off += (ssize_t)sizeof(struct inotify_event) + (ssize_t)ie->len;
            }
        }
        g_hotplug_epoch++;
        CGM_EV_TRACE(CGM_EV_HOTPLUG_EPOCH, g_hotplug_epoch);
    }
}

static int topology_changed(void)
{
    hotplug_ensure();
    if (g_inotify_fd < 0 || g_inotify_wd < 0) return 1;
    return g_hotplug_epoch != g_discovered_epoch;
}

/* ---------------- 轴3：槽位状态机 ---------------- */
static void slot_release(int slot)
{
    slot_t *s = &g_slots[slot];
    /* ★ R578：关闭全部成员接口 fd（mfd[0]==fd，跳过避免双重 close）。 */
    for (int m = 1; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++)
        if (s->mfd[m] >= 0) { close(s->mfd[m]); s->mfd[m] = -1; }
    s->mfd_n = 0;
    if (s->fd >= 0) close(s->fd);
    if (s->btn_code) { free(s->btn_code); s->btn_code = NULL; }
    s->fd = -1;
    s->state = ST_IDLE;
    s->aligned = 0;
    s->key = 0;
    s->has_pending = 0;
    s->dropped = 0;
    s->sync_key = 0;
    s->btn_n = 0;
    s->axis.ax_n = 0;
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
    s->match = NULL;
    memset(&s->pad, 0, sizeof s->pad);
}

static int pad_taken_by(const pad_t *pd)
{
    for (int i = 0; i < 4; i++)
        if (g_slots[i].state != ST_IDLE && !strcmp(g_slots[i].pad.devpath, pd->devpath))
            return i;
    return -1;
}

static int slot_alloc(int slot)
{
    slot_t *s = &g_slots[slot];
    if (s->state == ST_READY) return s->fd;
    for (int p = 0; p < g_pad_n; p++) {
        if (pad_taken_by(&g_pads[p]) >= 0) continue;
        char path[128];
        int fd;
        struct stat st;
        memcpy(&s->pad, &g_pads[p], sizeof s->pad);
        snprintf(path, sizeof path, "/dev/input/%s", s->pad.evname);
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        if (fstat(fd, &st) < 0) { close(fd); continue; }
        s->fd = fd;
        s->pad.rdev = (unsigned long long)st.st_rdev;
        /* ★ R578：打开全部成员接口 fd（官方语义：事件按 input 接口独立投递，
         *   只开主 fd ⇒ 其余接口的按键/轴事件永远丢失）。mfd[0]=主 fd。
         *   先全部置 -1（0 是合法 fd 值，未初始化的 0 会被误当成有效 fd）。 */
        for (int m = 0; m < CGM_PAD_MAX_MEMBERS; m++) s->mfd[m] = -1;
        s->mfd_n = 0;
        for (int m = 0; m < s->pad.members && m < CGM_PAD_MAX_MEMBERS; m++) {
            if (m == 0) { s->mfd[0] = fd; s->mfd_n = 1; continue; }
            snprintf(path, sizeof path, "/dev/input/%s", s->pad.members_list[m]);
            int mfd = open(path, O_RDONLY | O_NONBLOCK);
            if (mfd < 0) {
                RARCH_LOG("[evdev] slot%d 成员 %s 打开失败 errno=%d\n",
                          slot, s->pad.members_list[m], errno);
                continue;
            }
            s->mfd[s->mfd_n++] = mfd;
        }
        s->state = ST_OPEN;
        return fd;
    }
    s->state = ST_IDLE;
    return -1;
}

/* ---------------- 轴4a：CALIBRATE ---------------- */
/* ★ R574（54 号真机「L1/R1 变成 L2/R2」根因，根治）：
 *   profile 的按键序号是"设备键序中的位次"。旧对齐只查键数/轴数/hat，不查
 *   "该序号位置上的实际 keycode 是否就是预期按键" ⇒ 当设备键序与 profile 假设
 *   不一致（如某手柄 BTN_TL2 排在 BTN_TL 前、或 profile 序号指向错误 keycode），
 *   aligned 仍判 2，直接套错位 profile ⇒ L1 位被写成 L2。
 *   此处对每个有固定预期 keycode 的按键（面键/肩键/select/start）做 keycode 级
 *   校验：profile 序号位置上的实际 keycode 必须等于预期。任一不匹配 ⇒ 该 profile
 *   对该设备错位 ⇒ 降级到按实际 keycode 的兜底映射（aligned=0，match=NULL）。
 *   dpad（hat/轴/按键序号）无固定 keycode，不参与此校验（其语义由 hat/轴处理）。 */
static int btn_codes_aligned(const cgm_prof *pr, const int *btn_code, int btn_n)
{
    /* ★ R574：只校验面键+肩键（0-7）。这些键的 keycode 序（BTN_SOUTH<BTN_EAST<
     *   BTN_NORTH<BTN_WEST<BTN_TL<BTN_TR<BTN_TL2<BTN_TR2）与 profile 典型序号
     *   （b=0,a=1,y=2,x=3,l=4,r=5,l2=6,r2=7）一致，校验可靠。select/start（10/11）
     *   的序号因设备额外键（BTN_GAMEPAD 等）偏移，不在此校验（其语义由兜底映射覆盖）。 */
    static const struct { int idx; int expect; } expects[] = {
        { 0, BTN_SOUTH }, { 1, BTN_EAST }, { 2, BTN_NORTH }, { 3, BTN_WEST },
        { 4, BTN_TL },   { 5, BTN_TR },  { 6, BTN_TL2 },  { 7, BTN_TR2 },
    };
    int i;
    for (i = 0; i < (int)(sizeof expects / sizeof expects[0]); i++) {
        int pi = expects[i].idx;
        int pos = pr->btn[pi];
        if (pos < 0) continue;               /* profile 未声明该键：不校验 */
        if (pos >= btn_n) return 0;          /* 序号越界：错位 */
        if (btn_code[pos] != expects[i].expect) return 0;   /* keycode 不符：错位 */
    }
    return 1;
}

/* ★ R576（55号方向性重构）：构建 keycode→RK 位直接映射表。
 *   扫描设备实际 keycode（btn_code[0..btn_n-1]），按 profile 语义把每个
 *   预期 keycode 映射到对应 RK 位。不依赖 profile 按键序号位次，直接按
 *   设备实际 keycode 建表 ⇒ 真机设备 keycode 与 profile 假设不符时仍能正确映射。
 *   profile 为 NULL 时，用标准游戏手柄 keycode 兜底建表（与 map_fallback 一致）。 */
static void build_keycode_map(slot_t *s, const cgm_prof *pr)
{
    int i;
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
    if (pr != NULL) {
        /* profile 语义：button index -> 预期 keycode -> RK 位 */
        static const struct { int bi; int exp; unsigned int rk; } m[] = {
            { 0, BTN_SOUTH, RK_A }, { 1, BTN_EAST, RK_B },
            { 2, BTN_NORTH, RK_Y }, { 3, BTN_WEST, RK_X },
            { 4, BTN_TL, RK_TL1 }, { 5, BTN_TR, RK_TR1 },
            { 6, BTN_TL2, RK_TL2 }, { 7, BTN_TR2, RK_TR2 },
            { 10, BTN_SELECT, RK_SELECT }, { 11, BTN_START, RK_START },
        };
        for (i = 0; i < (int)(sizeof m / sizeof m[0]); i++) {
            /* 找到设备键序中 keycode == m[i].exp 的位置，把该 keycode 映射到 RK 位。
             * 直接按 keycode 匹配，不依赖 profile 的 btn[] 序号位次。 */
            for (int p = 0; p < s->btn_n; p++) {
                if (s->btn_code[p] == m[i].exp) {
                    s->rk_by_keycode[m[i].exp] = m[i].rk;
                    break;
                }
            }
        }
        /* dpad 按键序号：按 profile 的 btn_up/dn/lf/rt 序号位置的实际 keycode 映射 */
        {
            int dpad_pos[4] = { pr->btn_up, pr->btn_dn, pr->btn_lf, pr->btn_rt };
            unsigned short dpad_exp[4] = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT };
            unsigned int dpad_rk[4] = { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT };
            for (i = 0; i < 4; i++) {
                int pos = dpad_pos[i];
                if (pos >= 0 && pos < s->btn_n && s->btn_code[pos] == dpad_exp[i])
                    s->rk_by_keycode[dpad_exp[i]] = dpad_rk[i];
            }
        }
    } else {
        /* 兜底：标准游戏手柄 keycode → RK 位（与 map_fallback 一致，扩展更多 keycode） */
        s->rk_by_keycode[BTN_SOUTH] = RK_A;
        s->rk_by_keycode[BTN_EAST] = RK_B;
        s->rk_by_keycode[BTN_NORTH] = RK_Y;
        s->rk_by_keycode[BTN_WEST] = RK_X;
        s->rk_by_keycode[BTN_TL] = RK_TL1;
        s->rk_by_keycode[BTN_TR] = RK_TR1;
        s->rk_by_keycode[BTN_TL2] = RK_TL2;
        s->rk_by_keycode[BTN_TR2] = RK_TR2;
        s->rk_by_keycode[BTN_SELECT] = RK_SELECT;
        s->rk_by_keycode[BTN_START] = RK_START;
        s->rk_by_keycode[BTN_DPAD_UP] = RK_UP;
        s->rk_by_keycode[BTN_DPAD_DOWN] = RK_DOWN;
        s->rk_by_keycode[BTN_DPAD_LEFT] = RK_LEFT;
        s->rk_by_keycode[BTN_DPAD_RIGHT] = RK_RIGHT;
        /* 扩展：常见游戏手柄 keycode */
        s->rk_by_keycode[BTN_GAMEPAD] = RK_A;   /* BTN_GAMEPAD == BTN_SOUTH 同位 */
        s->rk_by_keycode[BTN_JOYSTICK] = RK_A;  /* 老式摇杆 trigger 键 */
    }
    /* ★ R576 调试：记录映射表规模与 BTN_TR 是否映射（diag 构建） */
    {
        int n = 0;
        for (i = 0; i < 256; i++) if (s->rk_by_keycode[i]) n++;
        CGM_EV_TRACE(0x12u, (unsigned)(n | (s->rk_by_keycode[BTN_TR] ? 0x100 : 0)));
    }
}

static void slot_calibrate(int slot)
{
    slot_t *s = &g_slots[slot];
    unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
    struct input_id id;
    memset(keyb, 0, sizeof keyb);
    memset(absb, 0, sizeof absb);
    memset(&id, 0, sizeof id);
    memset(s->pad.name, 0, sizeof s->pad.name);
    /* ★ R578（官方语义）：capabilities 按接口独立 ⇒ 位图必须合并**全部成员 fd**，
     *   只读主 fd 会把另一接口上的按键/轴判为不存在（btn_n=0 / 轴漏枚举）。 */
    {
        int m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            unsigned long ab[BITS_TO_LONGS(ABS_MAX + 1)];
            int b;
            if (fd < 0) continue;
            memset(kb, 0, sizeof kb);
            memset(ab, 0, sizeof ab);
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb);
            ioctl(fd, EVIOCGBIT(EV_ABS, sizeof ab), ab);
            for (b = 0; b < (int)(sizeof keyb / sizeof keyb[0]); b++) keyb[b] |= kb[b];
            for (b = 0; b < (int)(sizeof absb / sizeof absb[0]); b++) absb[b] |= ab[b];
        }
    }
    ioctl(s->fd, EVIOCGID, &id);
    if (ioctl(s->fd, EVIOCGNAME(sizeof s->pad.name) - 1, s->pad.name) < 0
        || s->pad.name[0] == 0) {
        /* EVIOCGNAME 失败/为空时，从 sysfs 读设备名兜底（内核 input 设备 name 属性）。 */
        char spath[128];
        FILE *sf;
        snprintf(spath, sizeof spath, "/sys/class/input/%s/device/name", s->pad.evname);
        sf = fopen(spath, "r");
        if (sf) {
            if (fgets(s->pad.name, sizeof s->pad.name, sf) != NULL) {
                size_t L = strlen(s->pad.name);
                if (L && (s->pad.name[L - 1] == '\n' || s->pad.name[L - 1] == '\r'))
                    s->pad.name[L - 1] = 0;
            }
            fclose(sf);
        }
    }
    s->pad.vid = id.vendor; s->pad.pid = id.product; s->pad.ver = id.version;
    if (s->btn_code == NULL)
        s->btn_code = (int *)calloc(CGM_MAX_BTN, sizeof(int));
    if (s->btn_code == NULL) { s->btn_n = 0; s->state = ST_READY; return; }
    s->btn_n = build_btn_order(keyb, s->btn_code, CGM_MAX_BTN);
    /* ★ R578：轴按接口独立注册 ⇒ 对全部成员 fd 枚举并去重合并。 */
    {
        int m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            if (s->mfd[m] < 0) continue;
            (void)build_axis_order(s->mfd[m], absb, &s->axis, m > 0);
        }
    }
    /* 能力对齐（含 R574 keycode 级校验） */
    const cgm_prof *pr = match_prof(id.vendor, id.product, s->pad.name);
    int hat_need = (pr && (pr->hat_up || pr->hat_dn || pr->hat_lf || pr->hat_rt));
    int hat_have = has_bit(absb, ABS_HAT0X) || has_bit(absb, ABS_HAT0Y);
    int ax_need = (pr && (pr->ax_up || pr->ax_dn || pr->ax_lf || pr->ax_rt || pr->ax_l2 || pr->ax_r2));
    int ax_have = s->axis.ax_n > 0;
    int btn_have = s->btn_n > 0;
    int keycode_ok = (pr == NULL) || btn_codes_aligned(pr, s->btn_code, s->btn_n);
    if (pr && btn_have && keycode_ok && (!hat_need || hat_have) && (!ax_need || ax_have)) {
        s->aligned = 2;
    } else if (pr && btn_have && keycode_ok) {
        s->aligned = 1;
    } else {
        /* R574：profile 的按键序号与设备实际 keycode 不符 ⇒ 该 profile 对该设备错位，
         * 不套用 profile 映射，改走按实际 keycode 的兜底映射（避免 L1→L2 类错位）。 */
        s->aligned = 0;
        pr = NULL;
    }
    s->match = pr;
    build_keycode_map(s, pr);
    s->state = ST_READY;
    CGM_EV_TRACE(CGM_EV_OPENED, (unsigned)((slot << 16) | (unsigned)(atoi(s->pad.evname + 5) << 8)
                                           | (unsigned)s->btn_n));
    CGM_EV_TRACE(CGM_EV_VER, (unsigned)id.version);
    CGM_EV_TRACE(CGM_EV_VIDPID, (unsigned)(((unsigned)id.vendor << 16) | (unsigned)id.product));
    CGM_EV_TRACE(CGM_EV_PROFILE, pr ? (unsigned)(pr - g_prof) : 0xffffu);
    if (s->pad.members > 1)
        CGM_EV_TRACE(CGM_EV_PAD_MERGE, (unsigned)((slot << 8) | s->pad.members));
    RARCH_LOG("[evdev] slot%d 打开 %s  name='%s' vid:pid=%04x:%04x ver=%04x btn_n=%d "
              "ax_n=%d members=%d aligned=%d profile=%s\n",
              slot, s->pad.devpath, s->pad.name, id.vendor, id.product, (unsigned)id.version,
              s->btn_n, s->axis.ax_n, s->pad.members, s->aligned,
              pr ? pr->name : "(兜底映射)");
}

/* ---------------- 轴4b：统一状态同步 ---------------- */
static void ev_apply(int slot, const struct input_event *ev);
static void pad_sync(int slot)
{
    slot_t *s = &g_slots[slot];
    if (s->fd < 0 || s->state != ST_READY) return;
    /* ★ R578b（diff 合并模式，官方有状态协议语义）：
     *   "The input protocol is a stateful protocol. Events are emitted only when
     *    values of event codes have changed. ... Userspace may obtain the current
     *    state of event code values using the EVIOCG* ioctls."
     *   职责划分：事件流负责**瞬态**（press→release 在一帧内完成的快速跳变，
     *   EVIOCGKEY 快照看不到）；EVIOCG* 负责**兜底**事件流错过的状态迁移
     *   （成员接口 fd 上的按键、竞态丢失的 press/release）。
     *   合成内核当前态 cur，然后：
     *     · cur 中新按下的键 ⇒ 置位（事件流可能没送到的 press）
     *     · 上轮 sync 按下、本轮已不在 cur 的键 ⇒ 清位（错过的 release）
     *   不清零 s->key —— 事件流的增量保留，两层互不覆盖。 */
    {
        unsigned int cur = 0;
        int m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            int i;
            if (fd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) == 0) {
                for (i = 0; i <= KEY_MAX; i++)
                    if (has_bit(keyb, i)) {
                        unsigned int hit = 0;
                        if (i < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]))
                            hit = s->rk_by_keycode[i];
                        cur |= hit;
                    }
            }
        }
        s->key |= cur;                          /* 错过的 press */
        s->key &= ~(s->sync_key & ~cur);        /* 错过的 release（只清上轮 sync 认为按下的） */
        s->sync_key = cur;
    }
    {
        int a, m;
        /* ★ R578：轴按接口独立投递 ⇒ 对全部成员 fd 查询。
         *   轴的 ev_apply 由 value 直接计算置位/清位（幂等），全量应用无副作用。 */
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            if (fd < 0) continue;
            for (a = 0; a < s->axis.ax_n; a++) {
                struct input_absinfo ai;
                struct input_event e;
                if (ioctl(fd, EVIOCGABS(s->axis.ax_code[a]), &ai) < 0) continue;
                memset(&e, 0, sizeof e);
                e.type = EV_ABS; e.code = (unsigned short)s->axis.ax_code[a]; e.value = ai.value;
                ev_apply(slot, &e);
            }
            {
                unsigned short hats[2] = { ABS_HAT0X, ABS_HAT0Y };
                for (int h = 0; h < 2; h++) {
                    struct input_absinfo ai;
                    struct input_event e;
                    if (ioctl(fd, EVIOCGABS(hats[h]), &ai) < 0) continue;
                    memset(&e, 0, sizeof e); e.type = EV_ABS; e.code = hats[h]; e.value = ai.value;
                    ev_apply(slot, &e);
                }
            }
        }
    }
}

/* ---------------- 事件应用 ---------------- */
static unsigned int map_fallback(const struct input_event *ev)
{
    unsigned int bit = 0;
    if (ev->type == EV_KEY) {
        switch (ev->code) {
        case BTN_SOUTH: bit = RK_A; break;
        case BTN_EAST:  bit = RK_B; break;
        case BTN_NORTH: bit = RK_Y; break;
        case BTN_WEST:  bit = RK_X; break;
        case BTN_TL:    bit = RK_TL1; break;
        case BTN_TR:    bit = RK_TR1; break;
        case BTN_TL2:   bit = RK_TL2; break;
        case BTN_TR2:   bit = RK_TR2; break;
        case BTN_SELECT:bit = RK_SELECT; break;
        case BTN_START: bit = RK_START; break;
        case BTN_DPAD_UP:    bit = RK_UP; break;
        case BTN_DPAD_DOWN:  bit = RK_DOWN; break;
        case BTN_DPAD_LEFT:  bit = RK_LEFT; break;
        case BTN_DPAD_RIGHT: bit = RK_RIGHT; break;
        default: break;
        }
    } else if (ev->type == EV_ABS) {
        if (ev->code == ABS_HAT0Y)
            bit = (ev->value < 0) ? RK_UP : ((ev->value > 0) ? RK_DOWN : (RK_UP | RK_DOWN));
        else if (ev->code == ABS_HAT0X)
            bit = (ev->value < 0) ? RK_LEFT : ((ev->value > 0) ? RK_RIGHT : (RK_LEFT | RK_RIGHT));
    }
    return bit;
}

static int code_of_index(slot_t *s, int idx)
{
    if (idx < 0 || idx >= s->btn_n) return -1;
    return s->btn_code[idx];
}

static int ax_eval(int axis_spec, int dense, long dv, int flat)
{
    int want, pol;
    if (axis_spec == 0) return 0;
    if (axis_spec < 0) { want = -axis_spec - 1; pol = -1; }
    else               { want =  axis_spec - 1; pol =  1; }
    if (dense != want) return 0;
    return (dv * pol > flat) ? 1 : -1;
}

static void ev_apply(int slot, const struct input_event *ev)
{
    slot_t *s = &g_slots[slot];
    const cgm_prof *p = s->match;
    unsigned int hit = 0;
    int ax_direct = 0;
    /* ★ R576：EV_KEY 直接查 keycode→RK 位表，不依赖 profile 序号位次。
     *   表在 CALIBRATE 时按设备实际 keycode 建立，真机 keycode 与 profile
     *   假设不符时仍能正确映射（55号根因：旧间接链静默失败）。 */
    if (ev->type == EV_KEY) {
        if (ev->code < (unsigned)sizeof s->rk_by_keycode)
            hit = s->rk_by_keycode[ev->code];
    }
    if (p != NULL && hit == 0 && ev->type == EV_ABS) {
        if (p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt) {
            if (ev->code == ABS_HAT0Y)
                hit = (ev->value < 0) ? RK_UP
                    : ((ev->value > 0) ? RK_DOWN : (RK_UP | RK_DOWN));
            else if (ev->code == ABS_HAT0X)
                hit = (ev->value < 0) ? RK_LEFT
                    : ((ev->value > 0) ? RK_RIGHT : (RK_LEFT | RK_RIGHT));
        } else {
            int d = axis_dense(&s->axis, ev->code);
            if (d >= 0 && s->axis.cal[d][0] >= 0) {
                int c = s->axis.cal[d][0];
                int f = s->axis.cal[d][1];
                long dv = (long)ev->value - c;
                unsigned int set = 0, clr = 0;
                struct { int spec; unsigned int bit; } axes[6] = {
                    { p->ax_up, RK_UP }, { p->ax_dn, RK_DOWN },
                    { p->ax_lf, RK_LEFT }, { p->ax_rt, RK_RIGHT },
                    { p->ax_l2, RK_TL2 }, { p->ax_r2, RK_TR2 },
                };
                int has_any = 0, r;
                for (int i = 0; i < 6; i++) if (axes[i].spec) has_any = 1;
                if (has_any) {
                    for (int i = 0; i < 6; i++) {
                        r = ax_eval(axes[i].spec, d, dv, f);
                        if (r > 0) set |= axes[i].bit;
                        else if (r < 0) clr |= axes[i].bit;
                    }
                    s->key = (s->key | set) & ~clr;
                    ax_direct = 1;
                }
            }
        }
    }
    if (!ax_direct) {
        if (hit == 0) hit = map_fallback(ev);
        if (hit != 0) {
            if (ev->value != 0) s->key |= hit;
            else s->key &= ~hit;
        }
    }
}

/* ---------------- 对外接口 ---------------- */
int cgm_evdev_db_count(void) { return g_prof_n; }

int cgm_evdev_open(int slot)
{
    if (slot < 0 || slot > 3) return -1;
    slot_t *s = &g_slots[slot];
    if (s->state == ST_READY && s->fd >= 0) return s->fd;
    load_db(db_path_resolve());   /* R257 懒加载：启动链只走 poll->open，不调 init */
    {
        int did_scan = 0;
        if (topology_changed()) {
            pad_discover();
            g_discovered_epoch = g_hotplug_epoch;
            did_scan = 1;
            CGM_EV_TRACE(CGM_EV_RESCAN, (unsigned)slot);
        } else {
            /* 有界兜底：inotify 可能错过"事件早于 watch"的竞态（EV3 在 rkgame
             * watch 挂上前就建好唯一 pad ⇒ 无 IN_CREATE 事件 ⇒ epoch 不增）。
             * 仅在当前无任何可用 pad 时，最多每 1 秒重发现一次（非每帧，不破坏
             * 事件驱动上界）。 */
            int any_free = 0;
            for (int p = 0; p < g_pad_n; p++)
                if (pad_taken_by(&g_pads[p]) < 0) { any_free = 1; break; }
            if (!any_free) {
                time_t now = time(NULL);
                if (g_last_recheck == 0 || (now - g_last_recheck) >= 1) {
                    g_last_recheck = now;
                    pad_discover();
                    g_discovered_epoch = g_hotplug_epoch;
                    did_scan = 1;
                    CGM_EV_TRACE(CGM_EV_RESCAN, (unsigned)slot);
                }
            }
        }
        if (s->state == ST_IDLE) {
            int fd = slot_alloc(slot);
            if (fd < 0) {
                /* SKIP 只在本次确实做过发现/扫描后仍无可用 pad 时打一条；
                 * 空闲 slot 从未扫描则不打，保持 skip <= scan 的机制不变量。 */
                if (did_scan && !g_skip_logged[slot]) { g_skip_logged[slot] = 1; CGM_EV_TRACE(CGM_EV_SKIP_BACKOFF, slot); }
                CGM_EV_TRACE(CGM_EV_NOFREE, slot);
                return -1;
            }
            CGM_EV_TRACE(CGM_EV_SCAN, (unsigned)slot);
            slot_calibrate(slot);
        }
    }
    return s->fd;
}

int cgm_evdev_ready(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    if (g_slots[slot].state != ST_READY) (void)cgm_evdev_open(slot);
    return g_slots[slot].fd >= 0;
}

const char *cgm_evdev_profile_name(int slot)
{
    if (slot < 0 || slot > 3) return NULL;
    return g_slots[slot].match ? g_slots[slot].match->name : NULL;
}

unsigned int cgm_evdev_state(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    return g_slots[slot].key;
}

const char *cgm_evdev_devnode(int slot)
{
    if (slot < 0 || slot > 3) return "";
    return g_slots[slot].pad.devpath;
}

int cgm_evdev_btn_count(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    return g_slots[slot].btn_n;
}

int cgm_evdev_axis_code(int slot, int dense)
{
    if (slot < 0 || slot > 3 || dense < 0 || dense >= CGM_AX_N) return -1;
    return g_slots[slot].axis.ax_code[dense];
}

unsigned int cgm_evdev_poll(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    slot_t *s = &g_slots[slot];
    if (slot == 0) { hotplug_ensure(); hotplug_drain(); }
    if (s->fd < 0 || s->state != ST_READY) {
        (void)cgm_evdev_open(slot);
        if (s->state != ST_READY) return (int)s->key;
    }
    {
        struct stat st_now;
        int removed = 0;
        if (fstat(s->fd, &st_now) < 0
            || (unsigned long long)st_now.st_rdev != s->pad.rdev) {
            removed = 1;
        }
        if (!removed) {
            struct input_event one;
            ssize_t n = read(s->fd, &one, sizeof one);
            if (n < 0 && (errno == ENODEV || errno == EIO)) removed = 1;
            else if (n == 0) {
                g_zero_cnt[slot]++;
                if (g_zero_cnt[slot] >= 3) { removed = 1; g_zero_cnt[slot] = 0; }
            } else {
                g_zero_cnt[slot] = 0;
                s->pending = one; s->has_pending = 1;
            }
        }
        if (removed) {
            RARCH_LOG("[evdev] slot%d 设备已移除 ⇒ 释放并重发现\n", slot);
            CGM_EV_TRACE(CGM_EV_REMOVED, (unsigned)slot);
            slot_release(slot);
            g_discovered_epoch = 0;
            (void)cgm_evdev_open(slot);
            return (int)s->key;
        }
    }
    {
        struct input_event batch[32];
        int total = 0, ndrop = 0, resynced = 0;
        /* ★ R578（官方语义）：事件按 input 接口独立投递 ⇒ 事件流必须对**全部
         *   成员接口 fd** 逐一排空，只排主 fd 会漏掉其他接口的按键/轴事件
         *   （56 号真机根因）。SYN_DROPPED 丢弃状态为 slot 级，跨 fd/批保持。 */
        for (int m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int cur = s->mfd[m];
            if (cur < 0) continue;
            for (;;) {
                ssize_t n;
                /* pending 是主 fd 的单事件预探（removal 检测产物），只随主 fd 消费 */
                if (cur == s->fd && s->has_pending) {
                    memcpy(&batch[0], &s->pending, sizeof s->pending);
                    s->has_pending = 0;
                    n = (ssize_t)sizeof s->pending;
                } else {
                    n = read(cur, batch, sizeof batch);
                }
                if (n < 0) {
                    if (errno == ENODEV || errno == EIO) {
                        CGM_EV_TRACE(CGM_EV_REMOVED, (unsigned)(slot | 0x200));
                        slot_release(slot);
                        g_discovered_epoch = 0;
                        (void)cgm_evdev_open(slot);
                        return (int)s->key;
                    }
                    break;
                }
                if (n == 0) break;
                if (n % (ssize_t)sizeof(struct input_event) != 0) break;
                {
                    int cnt = (int)(n / (ssize_t)sizeof(struct input_event));
                    for (int i = 0; i < cnt; i++) {
                        const struct input_event *e = &batch[i];
                        total++;
                        /* ★ R577（官方语义）：SYN_DROPPED ⇒ 忽略至（含）下一 SYN_REPORT，
                         *   然后 EVIOCG* 查询当前态。丢弃状态为 slot 级持久标志，跨 read 保持。 */
                        if (e->type == EV_SYN && e->code == SYN_DROPPED) {
                            s->dropped = 1;
                            ndrop++;
                            CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)slot);
                            continue;
                        }
                        if (s->dropped) {
                            if (e->type == EV_SYN && e->code == SYN_REPORT) {
                                s->dropped = 0;
                                /* 官方："...query the device (using EVIOCG* ioctls)
                                 * to obtain its current state." ⇒ 在 SYN_REPORT 之后立即重同步。 */
                                pad_sync(slot);
                                resynced = 1;
                                CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)((slot << 8) | 0x01u));
                            }
                            continue;   /* 丢弃区间内的事件一律不应用 */
                        }
                        /* ★ R576：DIAG 记录事件内容（type/code/value），真机可见流过的事件 */
                        CGM_EV_TRACE(CGM_EV_KEYEVENT,
                            (unsigned)(((unsigned)e->type << 16) | ((unsigned)e->code << 8)
                                       | ((unsigned)(e->value & 0xff))));
                        ev_apply(slot, e);
                    }
                }
            }
        }
        if (ndrop > 0 && !resynced)
            /* 本批未等到 SYN_REPORT：丢弃状态已持久保持，等下一批 SYN_REPORT 再重同步。
             * 不再在此处提前 pad_sync（旧实现在此提前重同步，违反官方时序）。 */
            CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)((slot << 8) | (unsigned)(ndrop & 0xff)));
        if (total > 0)
            CGM_EV_TRACE(CGM_EV_DRAINED, (unsigned)((slot << 8) | (unsigned)(total & 0xff)));
    }
    /* ★ R578（方向性修正，遵从 kernel.org event-codes.html 官方有状态协议语义）：
     *   "The input protocol is a stateful protocol. Events are emitted only when
     *    values of event codes have changed. ... Userspace may obtain the current
     *    state of event code values using the EVIOCG* ioctls defined in linux/input.h."
     *   此前实现把 pad_sync()（EVIOCGKEY/EVIOCGABS 查询内核当前态）仅当 SYN_DROPPED
     *   之后的兜底，正常流程完全依赖事件流。56 号真机铁证：事件流里 EV_KEY=0
     *   （按键事件未投递到客户端），但手柄在 RetroArch 等模拟器全键位自动识别
     *   ⇒ 内核 evdev 层面按键状态是**可查的**。
     *   方向性修正：每帧主动用 EVIOCG* 查询内核当前态重建位域，作为**权威当前态**，
     *   不依赖事件流是否完整投递按键事件。这是有状态协议的标准用法：
     *   事件流负责增量、EVIOCG* 负责当前态，两者以内核态为准（EVIOCGKEY 返回的
     *   就是内核维护的当前按下状态，最权威）。
     *   不针对任何个别手柄，不设阈值、不做屏蔽。 */
    pad_sync(slot);
    return (int)s->key;
}
