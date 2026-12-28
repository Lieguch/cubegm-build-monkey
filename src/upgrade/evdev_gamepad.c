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
    /* ★ R591：成员接口能力并集，用于区分「同一柄多接口（能力互补）」与
     *   「1拖2 接收器下两柄（能力重叠）」。 */
    unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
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
    /* ★ R585：位域按**来源**分离，最后合并成 s->key，禁止跨来源清除。
     *   60号教训：pad_sync 每帧用 EVIOCGABS 回写 hat（value==0 时清掉该轴两位），
     *   把事件流/其它来源刚置上的方向位抹掉 ⇒ 方向位永远出不来。
     *   key_key   = EV_KEY 事件 + EVIOCGKEY 当前态
     *   key_hat   = ABS_HAT0X/Y（事件流 + EVIOCGABS）
     *   key_ax    = profile 轴映射（ax_up/dn/lf/rt 或 hat 分支、l2_ax/r2_ax 轴扳机）
     *   key_stick = 兜底左摇杆方向（profile 未声明方向来源时的 ABS_X/ABS_Y） */
    unsigned int key_key, key_hat, key_ax, key_stick;
    /* ★ R587：原厂 joystick.zip 标定表模式（USB_Table[24] 口径，1:1 复刻 joydev + 0xc150） */
    int          use_fcfg;
    long         fcfg_tab[24];            /* USB_Table[0..23]（12..23 补齐 0） */
    short        jsnum_of_keycode[1024];  /* keycode → joydev keymap 序号（-1 = 非 joydev 键） */
    unsigned char fcfg_abs_of_js[64];     /* joydev 轴号 j → ABS code（255=无） */
    unsigned int  fcfg_ax_bits[64];       /* 每个 joydev 轴号当前贡献的方向位（组内按位或合并） */
    int          fcfg_nabs;               /* joydev nabs */
    int          fcfg_corr_en[64];        /* JS_CORR_BROKEN 启用条件（max != min） */
    int          fcfg_corr_c0[64], fcfg_corr_c1[64], fcfg_corr_c2[64], fcfg_corr_c3[64];
    /* 仅 diag 探针的边沿状态（不参与逻辑） */
    unsigned int last_kb[16];
    int      last_axv[64];
    int      last_axv_init;
    unsigned int last_key;
    int      last_key_init;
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
static time_t  g_last_recheck = 0;   /* 空闲槽仅在有未占用手柄时的有界兜底重发现 */
static int     g_recheck_miss = 0;   /* R587：连续无热插拔事件的空补扫次数（上限 3） */

/* ---------------- 原厂内建标定表 joystick.zip（R587） ----------------
 * 机制依据（机器码 + 内核官方源码双证，非型号补丁）：
 *   · 原厂 GetJoystickConfig @0x29d48：查 `<work>/joystick.zip` 中
 *     `<vid>_<pid>_<ver>`（ic=1 不区分大小写），找不到再查 `<vid>_<pid>`；
 *     逗号/空格/分号/换行分隔，逐 token 调 buttontoi @0x151e4 写入 USB_Table[i]。
 *   · buttontoi 返回值就是 RK 位域本身（A=0x2000、B=0x4000、X=0x1000、Y=0x8000、
 *     TL1/TL3=0x400、TR1/TR3=0x800、TL2=0x100、TR2=0x200、SELECT=1、START=8、
 *     UP/DOWN/LEFT/RIGHT=0x10/0x40/0x80/0x20、数字/"0"=strtol 十进制）。
 *   · USB_Table[0..11] 对应 js_event.number = 0..11；USB_Table[16..23]（字节偏移
 *     0x40..0x5c）对应 js 轴号（方向组按 0xc400..0xc594 机器码：
 *       0x44/0x4c → UP(0x10)/DOWN(0x40)，清 ~0x50
 *       0x40/0x48 → LEFT(0x80)/RIGHT(0x20)，清 ~0xa0
 *       0x50/0x58 → 0x1000/0x4000，0x54/0x5c → 0x8000/0x2000）。
 *   · js_event.number 与 js 轴号的权威编号来自 kernel v4.4 drivers/input/joydev.c
 *     joydev_connect（当轮联网核实原文）：
 *       keymap：先扫 [BTN_JOYSTICK(0x120)..KEY_MAX] 升序，再扫 [BTN_MISC(0x100)..BTN_JOYSTICK) 升序；
 *               只收 code >= BTN_MISC（joydev_event 对 code<BTN_MISC 直接 return）；
 *       absmap：对所有 absbit（含 ABS_HAT0X/HAT0Y，不设 ABS_MISC 上限）升序编号。
 *   · 62号实测根因：0810:0001 在官方 controller_db 命中的通用 Twin USB Joystick
 *     profile 把肩键写为 l=6 r=7 l2=4 r2=5，而本机物理 L1/L2、R1/R2 与原厂内建标定
 *     `0810_0001_0110`（`Y,B,A,X,TL1,TR1,TL2,TR2,SELECT,START,...`）一致。
 *     因此：凡设备命中**原厂出厂内建标定表**，以原厂表为权威映射；
 *     未命中原厂表的设备仍走 controller_db + 修正后的兜底。通用机制，无型号写死。 */
#define CGM_FCFG_MAX 32
typedef struct {
    unsigned short vid, pid, ver;
    int have_ver;              /* 1 = VID_PID_VER 精确表，0 = VID_PID 通用表 */
    long btn[24];              /* USB_Table[0..23]（0..11=按键 token，16..23=轴号） */
    int  valid;                /* 读到非空表且至少含一个非零按键/方向 token */
} cgm_fcfg_t;
static cgm_fcfg_t g_fcfg[CGM_FCFG_MAX];
static int        g_fcfg_n;
static int        g_fcfg_loaded;

/* 弱符号声明：与产品同名全局/函数链接到 factory_image.S 与专有函数 TU；
 * 单测未链接 factory_image.S 时弱符号为 NULL（function）或 0（object），自动回退
 * 到 env CGM_JOYSTICK_ZIP / 工作目录 joystick.zip，保证 host 单测无需 factory_image。 */
extern unsigned char work_path[256] __attribute__((weak));
typedef unsigned int cgm_gh_u4;
extern cgm_gh_u4 *OpenZipU(void *, unsigned int, unsigned int) __attribute__((weak));
extern cgm_gh_u4 FindZipItemA(cgm_gh_u4 *, char *, unsigned char, int *, void *) __attribute__((weak));
extern cgm_gh_u4 UnzipItem(cgm_gh_u4 *, int, void *, unsigned int, unsigned int) __attribute__((weak));
extern cgm_gh_u4 CloseZipU(cgm_gh_u4 *) __attribute__((weak));
extern long buttontoi(char *) __attribute__((weak));

static long fcfg_token_val(char *tok)
{
    if (buttontoi) return buttontoi(tok);   /* 产品环境：复用原厂 buttontoi 1:1 */
    /* 离线测试兜底：与 buttontoi.c 逐分支同值（仅当 buttontoi 未链接时到达） */
    if (!strcmp(tok, "A")) return 0x2000;
    if (!strcmp(tok, "B")) return 0x4000;
    if (!strcmp(tok, "X")) return 0x1000;
    if (!strcmp(tok, "Y")) return 0x8000;
    if (!strcmp(tok, "SELECT")) return 1;
    if (!strcmp(tok, "START")) return 8;
    if (!strcmp(tok, "UP")) return 0x10;
    if (!strcmp(tok, "DOWN")) return 0x40;
    if (!strcmp(tok, "LEFT")) return 0x80;
    if (!strcmp(tok, "RIGHT")) return 0x20;
    if (!strcmp(tok, "TL1") || !strcmp(tok, "TL3")) return 0x400;
    if (!strcmp(tok, "TR1") || !strcmp(tok, "TR3")) return 0x800;
    if (!strcmp(tok, "TL2")) return 0x100;
    if (!strcmp(tok, "TR2")) return 0x200;
    if (!strcmp(tok, "RESET")) return -2147483648L;
    return strtol(tok, (char **)0, 10);
}

static int fcfg_parse_buf(cgm_fcfg_t *out, const char *buf)
{
    int ntok = 0, nonz = 0;
    const char *p = buf;
    while (*p && ntok < 24) {
        char tok[64];
        int tl = 0;
        while (*p == ',' || *p == ' ' || *p == ';' || *p == '\r' || *p == '\n' || *p == '\t' || *p == 10) p++;
        if (!*p) break;
        while (*p && !(*p == ',' || *p == ' ' || *p == ';' || *p == '\r' || *p == '\n' || *p == '\t')) {
            if (tl < (int)sizeof(tok) - 1) tok[tl++] = *p;
            p++;
        }
        tok[tl] = 0;
        if (tl == 0) continue;
        /* 原厂 GetJoystickConfig 遇空 token 不递增 i（0x29f40 cmp r2,r5 bhi 才写） */
        out->btn[ntok++] = fcfg_token_val(tok);
    }
    for (int i = 0; i < ntok; i++) if (out->btn[i] != 0) nonz = 1;
    out->valid = (ntok > 0 && nonz) ? 1 : 0;
    return out->valid;
}

static void fcfg_add_from_buf(const char *buf, unsigned short vid, unsigned short pid,
                              unsigned short ver, int have_ver)
{
    cgm_fcfg_t tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.vid = vid; tmp.pid = pid; tmp.ver = ver; tmp.have_ver = have_ver;
    if (!fcfg_parse_buf(&tmp, buf)) return;
    /* 同键只保留第一份（versioned 与 generic 分开存，查找时 versioned 优先） */
    for (int i = 0; i < g_fcfg_n; i++) {
        if (g_fcfg[i].vid == vid && g_fcfg[i].pid == pid &&
            g_fcfg[i].ver == ver && g_fcfg[i].have_ver == have_ver) return;
    }
    if (g_fcfg_n < CGM_FCFG_MAX) g_fcfg[g_fcfg_n++] = tmp;
}

static cgm_gh_u4 *s_fcfg_hz;
static int        s_fcfg_hz_tried;

static cgm_gh_u4 *fcfg_hz(void)
{
    if (getenv("CGM_DISABLE_FCFG")) return NULL;   /* 显式关闭原厂表（单测隔离 / 现场 A/B 对照） */
    if (s_fcfg_hz_tried) return s_fcfg_hz;
    s_fcfg_hz_tried = 1;
    if (!OpenZipU || !FindZipItemA || !UnzipItem || !CloseZipU) return NULL;
    const char *env_zip = getenv("CGM_JOYSTICK_ZIP");
    char cand[320];
    if (env_zip && env_zip[0]) {
        s_fcfg_hz = OpenZipU((void *)env_zip, 0, 2);
        if (s_fcfg_hz) return s_fcfg_hz;
    }
    if (work_path && work_path[0]) {
        snprintf(cand, sizeof cand, "%s/joystick.zip", (const char *)work_path);
        s_fcfg_hz = OpenZipU((void *)cand, 0, 2);
        if (s_fcfg_hz) return s_fcfg_hz;
    }
    const char *dirs[2] = { "/sdcard/cubegm", "/mnt/sdcard/cubegm" };
    for (int i = 0; i < 2; i++) {
        snprintf(cand, sizeof cand, "%s/joystick.zip", dirs[i]);
        s_fcfg_hz = OpenZipU((void *)cand, 0, 2);
        if (s_fcfg_hz) return s_fcfg_hz;
    }
    return NULL;
}

/* 按 (vid,pid,ver) 查询原厂标定表（整包句柄常驻，按设备键缓存正负结果） */
static const cgm_fcfg_t *fcfg_lookup(unsigned short vid, unsigned short pid, unsigned short ver)
{
    static unsigned char s_ze[304];
    cgm_gh_u4 *hz = fcfg_hz();
    if (!hz) return NULL;

    /* 查找缓存中是否已有本 (vid,pid,ver) 记录（含“查过但没有”的负缓存） */
    static struct { unsigned short v, p, ver; int idx; } s_cache[64];
    static int s_cache_n;
    for (int i = 0; i < s_cache_n; i++) {
        if (s_cache[i].v == vid && s_cache[i].p == pid && s_cache[i].ver == ver) {
            return s_cache[i].idx >= 0 ? &g_fcfg[s_cache[i].idx] : NULL;
        }
    }
    int found_gidx = -1;
    {
        char name[32];
        int index = -1;
        unsigned int uncsz = 0;
        /* 先 %04x_%04x_%04x 后 %04x_%04x（与 0x29dd4..0x29fe8 机器码顺序一致） */
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0) snprintf(name, sizeof name, "%04x_%04x_%04x", vid, pid, ver);
            else           snprintf(name, sizeof name, "%04x_%04x", vid, pid);
            if (FindZipItemA(hz, name, 1, &index, s_ze) == 0) {
                memcpy(&uncsz, s_ze + 296, 4);
                if (uncsz > 0 && uncsz < 4096) {
                    char *buf = (char *)malloc(uncsz + 1);
                    if (buf) {
                        if (UnzipItem(hz, index, buf, 0, 3) == 0) {
                            buf[uncsz] = 0;
                            found_gidx = g_fcfg_n;
                            if (g_fcfg_n < CGM_FCFG_MAX) {
                                memset(&g_fcfg[g_fcfg_n], 0, sizeof(g_fcfg[g_fcfg_n]));
                                g_fcfg[g_fcfg_n].vid = vid;
                                g_fcfg[g_fcfg_n].pid = pid;
                                g_fcfg[g_fcfg_n].ver = (pass == 0) ? ver : 0;
                                g_fcfg[g_fcfg_n].have_ver = (pass == 0) ? 1 : 0;
                                if (fcfg_parse_buf(&g_fcfg[g_fcfg_n], buf)) g_fcfg_n++;
                                else found_gidx = -1;
                            } else found_gidx = -1;
                        }
                        free(buf);
                    }
                }
                break;   /* 命中任一条目即停（与原厂 zr==0 分支一致，不再回退查短名） */
            }
        }
    }
    if (s_cache_n < 64) {
        s_cache[s_cache_n].v = vid; s_cache[s_cache_n].p = pid;
        s_cache[s_cache_n].ver = ver; s_cache[s_cache_n].idx = found_gidx;
        s_cache_n++;
    }
    return found_gidx >= 0 ? &g_fcfg[found_gidx] : NULL;
}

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
    /* ★ R580d（58号卡顿证据）：每次调用 2 次 fopen 探测（每 15ms 轮询 × 2 slot
     *   ⇒ 每秒 ~130 次 SD 访问 = 用户可感知卡顿）。结果缓存：env 优先，探测
     *   成功即定格（文件在会话内不会消失；失败不缓存，保留下次重试）。 */
    static const char *s_resolved;
    const char *env = getenv("CGM_CTRL_DB");
    const char *cands[] = { CGM_DB_PATH_CANDIDATES, NULL };
    int i;
    if (env && env[0]) return env;
    if (s_resolved) return s_resolved;
    for (i = 0; cands[i]; i++) {
        FILE *probe = fopen(cands[i], "r");
        if (probe) { fclose(probe); s_resolved = cands[i]; return s_resolved; }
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

/* ★ R581（官方对齐，遵从 systemd udev input_id builtin——ID_INPUT_JOYSTICK 属性的
 *   权威判定实现，github.com/systemd/systemd src/udev/udev-builtin-input_id.c）：
 *   旧判据"BTN_* 三单点 || 单 ABS_X"与官方存在三处偏差，实测后果：
 *     · 单 ABS_X 即判手柄 ⇒ 单轴设备/带 ABS_X 杂散位的键盘误判（58/59 号真机
 *       "键盘占 slot0、手柄顺延 slot1"的机制根因候选）；
 *     · 无键盘 un-detection ⇒ 带杂散 joystick 位的键盘误判（官方专门处理）。
 *   官方逻辑（逐条对应 systemd test_pointers()）：
 *     has_abs_coordinates = ABS_X && ABS_Y（单位置不构成坐标）
 *     num_joystick_buttons = BTN_JOYSTICK..BTN_DIGI-1 + BTN_TRIGGER_HAPPY1..40 +
 *                            BTN_DPAD_UP..BTN_DPAD_RIGHT 的 keybit 计数
 *       （仅当 keybit 无 BTN_JOYSTICK-1=BTN_MOUSE 尾位时才计——跳过落入
 *         joystick 区的多键鼠标，官方注释同源）
 *     num_joystick_axes = ABS_RX..ABS_PRESSURE-1 的 absbit 计数
 *     has_abs_coordinates ⇒ 需 buttons>0 或 axes>0 才 is_joystick（且排除
 *       stylus/pen/touch/mouse 分支）
 *     无 abs_coordinates ⇒ buttons>0 或 axes>0 即 is_joystick
 *     un-detection：well-known 键盘键（CTRL/CAPSLOCK/NUMLOCK/INSERT/MUTE/CALC/
 *       FILE/MAIL/PLAYPAUSE/BRIGHTNESSDOWN）≥4 个，或 buttons+axes<2 ⇒ 非 joystick
 *       （官方："Some keyboards have random joystick bits set."）*/
static int is_gamepad(const unsigned long *keyb, const unsigned long *absb)
{
    int num_buttons = 0, num_axes = 0, num_well_known = 0, i;
    /* num_joystick_buttons：仅当 BTN_JOYSTICK 前一位（BTN_MOUSE 尾）不在 keybit
     *   时才计（官方：多键鼠标落入 joystick 区的排除）。 */
    if (!has_bit(keyb, BTN_JOYSTICK - 1)) {
        for (i = BTN_JOYSTICK; i < BTN_DIGI; i++)
            if (has_bit(keyb, i)) num_buttons++;
        for (i = BTN_TRIGGER_HAPPY1; i <= BTN_TRIGGER_HAPPY40; i++)
            if (has_bit(keyb, i)) num_buttons++;
        for (i = BTN_DPAD_UP; i <= BTN_DPAD_RIGHT; i++)
            if (has_bit(keyb, i)) num_buttons++;
    }
    for (i = ABS_RX; i < ABS_PRESSURE; i++)
        if (has_bit(absb, i)) num_axes++;
    {
        int has_abs_xy = has_bit(absb, ABS_X) && has_bit(absb, ABS_Y);
        if (has_abs_xy) {
            if (num_buttons > 0 || num_axes > 0) return 1;   /* is_joystick */
        } else if (num_buttons > 0 || num_axes > 0) {
            return 1;
        }
    }
    /* un-detection（官方原文）："Some keyboards have random joystick bits set." */
    {
        static const int well_known[] = {
            KEY_LEFTCTRL, KEY_CAPSLOCK, KEY_NUMLOCK, KEY_INSERT, KEY_MUTE,
            KEY_CALC, KEY_FILE, KEY_MAIL, KEY_PLAYPAUSE, KEY_BRIGHTNESSDOWN,
        };
        (void)num_well_known;
        for (i = 0; i < (int)(sizeof well_known / sizeof well_known[0]); i++)
            if (has_bit(keyb, well_known[i])) num_well_known++;
        if (num_well_known >= 4) return 0;
        if (num_buttons + num_axes < 2) return 0;
    }
    return 1;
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

/* ★ R591（1拖2 双柄被识别为同一个的根因修复）：
 *   同一 hid 父设备下的多个 eventN 只有「能力互补」才是同一物理手柄的多接口
 *   拆分（56号：input1/input2 轴与按键分属不同接口）；若两者声明重叠的手柄
 *   键/轴，则是 1拖2 接收器下的两个独立手柄（0810:0001 两柄各占一个 input
 *   节点、能力完全相同：61/62号真机 trace 0x1409=0x00000fff ×2、
 *   0x1580=0x00030027 ×2 铁证）。重叠 ⇒ 不合并，各自独立 pad/slot，
 *   与原厂 joydev 每 input_dev 一个 jsN 的 1:1 行为一致。 */
static int cap_overlap_gamepad(const unsigned long *ka, const unsigned long *aa,
                               const unsigned long *kb, const unsigned long *ab)
{
    int i;
    for (i = BTN_MISC / LONG_BITS; i < (int)BITS_TO_LONGS(KEY_MAX + 1); i++)
        if (ka[i] & kb[i]) return 1;
    for (i = 0; i < (int)BITS_TO_LONGS(ABS_MAX + 1); i++)
        if (aa[i] & ab[i]) return 1;
    return 0;
}

static void pad_discover(void)
{
    char names[16][16], hids[16][160];
    unsigned long keys[16][BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long abss[16][BITS_TO_LONGS(ABS_MAX + 1)];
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
            unsigned long *keyb = keys[i], *absb = abss[i];
            snprintf(pth, sizeof pth, "/dev/input/%s", names[i]);
            tfd = open(pth, O_RDONLY | O_NONBLOCK);
            if (tfd < 0) continue;
            memset(keyb, 0, sizeof(keyb[0]) * BITS_TO_LONGS(KEY_MAX + 1));
            memset(absb, 0, sizeof(absb[0]) * BITS_TO_LONGS(ABS_MAX + 1));
            {
                int rk = ioctl(tfd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb);
                int ra = ioctl(tfd, EVIOCGBIT(EV_ABS, sizeof absb), absb);
                /* ★ R587：删除每次发现都对每个 eventN 格式化 10 个 %08x 的两条 RARCH_LOG
                 *   （R580 定位仪器已完成使命；62号空闲槽每秒全量重扫时它在手柄线程里放大开销）。
                 *   保留 diag 探针（仅 -DCGM_DIAG_TRACE_INPUT 编译）。 */
                for (int wq = 0; wq < (int)BITS_TO_LONGS(KEY_MAX + 1); wq++) {
                    if (keyb[wq])
                        CGM_EV_TRACE(0x1400u | (unsigned)wq, (unsigned)(keyb[wq] & 0xfffffffful));
                }
                for (int wq = 0; wq < (int)BITS_TO_LONGS(ABS_MAX + 1); wq++) {
                    if (absb[wq])
                        CGM_EV_TRACE(0x1580u | (unsigned)wq, (unsigned)(absb[wq] & 0xfffffffful));
                }
                if (rk < 0 || ra < 0)
                    CGM_EV_TRACE(0x15f0u, (unsigned)errno & 0xffffu);
            }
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
            if (hids[i][0] != 0 && !strcmp(g_pads[p].hid_devpath, hids[i])
                && !cap_overlap_gamepad(keys[i], abss[i], g_pads[p].keyb, g_pads[p].absb)) {
                /* ★ R578：保存全部成员节点名（旧实现只 members++，成员节点名
                 *   丢失 ⇒ slot 只开主 fd，其余接口的事件永远读不到）。
                 * ★ R591：仅能力互补时合并；能力重叠 = 1拖2 的另一柄，独立成 pad。 */
                if (g_pads[p].members < CGM_PAD_MAX_MEMBERS)
                    snprintf(g_pads[p].members_list[g_pads[p].members],
                             sizeof g_pads[p].members_list[0], "%s", names[i]);
                g_pads[p].members++;
                for (int w = 0; w < (int)BITS_TO_LONGS(KEY_MAX + 1); w++)
                    g_pads[p].keyb[w] |= keys[i][w];
                for (int w = 0; w < (int)BITS_TO_LONGS(ABS_MAX + 1); w++)
                    g_pads[p].absb[w] |= abss[i][w];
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
            memcpy(pd->keyb, keys[i], sizeof pd->keyb);
            memcpy(pd->absb, abss[i], sizeof pd->absb);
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
    if (g_inotify_fd < 0 || g_inotify_wd < 0) return 0;   /* 无 inotify 时不每帧全量扫 */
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
    s->key_key = s->key_hat = s->key_ax = s->key_stick = 0;
    s->use_fcfg = 0;
    memset(s->fcfg_ax_bits, 0, sizeof s->fcfg_ax_bits);
    s->has_pending = 0;
    s->dropped = 0;
    s->sync_key = 0;
    s->btn_n = 0;
    s->axis.ax_n = 0;
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
    s->match = NULL;
    memset(&s->pad, 0, sizeof s->pad);
    g_recheck_miss = 0;   /* 拔插释放后重新允许有界兜底发现 */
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
/* profile 槽位序号（key_slot 口径：0 b,1 a,2 y,3 x,4 l,5 r,6 l2,7 r2,8 l3,9 r3,10 sel,11 st）-> RK 位。
 * 与测试装置 keymap 及文件头注释逐位一致（y 槽=0x1000，x 槽=0x8000）。l3/r3 rkgame 无对应位。 */
static const unsigned int slot_rk[12] = {
    0x2000u, 0x4000u, 0x1000u, 0x8000u, 0x0400u, 0x0800u,
    0x0100u, 0x0200u, 0x0000u, 0x0000u, 0x0001u, 0x0008u
};

static int btn_has(const slot_t *s, int code)
{
    for (int i = 0; i < s->btn_n; i++) if (s->btn_code[i] == code) return 1;
    return 0;
}

static int pr_max_pos(const cgm_prof *pr)
{
    int mx = -1;
    for (int i = 0; i < 12; i++) if (pr->btn[i] > mx) mx = pr->btn[i];
    if (pr->btn_up > mx) mx = pr->btn_up;
    if (pr->btn_dn > mx) mx = pr->btn_dn;
    if (pr->btn_lf > mx) mx = pr->btn_lf;
    if (pr->btn_rt > mx) mx = pr->btn_rt;
    return mx;
}

static int code_already_in_map(const slot_t *s, int code)
{
    return (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0])
            && s->rk_by_keycode[code] != 0);
}

static void map_at(slot_t *s, int code, unsigned int rk)
{
    if (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]) && rk)
        s->rk_by_keycode[code] |= rk;
}

/* ★ R587：按 kernel v4.4 drivers/input/joydev.c joydev_connect 原样构建 keymap/absmap。
 *   keymap：先 [BTN_JOYSTICK(0x120)..KEY_MAX]，再 [BTN_MISC(0x100)..0x120)，仅收 code>=BTN_MISC；
 *   absmap：对全部 absbit（0..ABS_MAX，含 HAT）升序编号；并计算 joydev 的 JS_CORR_BROKEN
 *   校正系数（0x8000 满量程，见 joydev_connect / joydev_correct）。 */
static void build_joydev_map(int fd, short *jsnum_out, unsigned char *abs_of_js, int *nabs_out,
                             int *cen, int *c0, int *c1, int *c2, int *c3)
{
    unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
    unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
    int i, nk = 0, na = 0;
    memset(keyb, 0, sizeof keyb);
    memset(absb, 0, sizeof absb);
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absb), absb);
    if (jsnum_out) for (i = 0; i < 1024; i++) jsnum_out[i] = -1;
    for (i = BTN_JOYSTICK; i <= KEY_MAX; i++) {
        if (has_bit(keyb, i)) {
            if (jsnum_out && (i - BTN_MISC) < 1024) jsnum_out[i - BTN_MISC] = (short)nk;
            nk++;
        }
    }
    for (i = BTN_MISC; i < BTN_JOYSTICK; i++) {
        if (has_bit(keyb, i)) {
            if (jsnum_out && (i - BTN_MISC) < 1024) jsnum_out[i - BTN_MISC] = (short)nk;
            nk++;
        }
    }
    for (i = 0; i < ABS_CNT && i < ABS_MAX + 1; i++) {
        if (!has_bit(absb, i)) continue;
        if (abs_of_js && na < 64) abs_of_js[na] = (unsigned char)i;
        if (abs_of_js && na < 64) {
            struct input_absinfo ai;
            cen[na] = 0; c0[na] = c1[na] = c2[na] = c3[na] = 0;
            if (ioctl(fd, EVIOCGABS(i), &ai) == 0 && ai.maximum != ai.minimum) {
                int t = (ai.maximum + ai.minimum) / 2;
                int u;
                cen[na] = 1;
                c0[na] = t - ai.flat;
                c1[na] = t + ai.flat;
                u = (ai.maximum - ai.minimum) / 2 - 2 * ai.flat;
                if (u) { c2[na] = (1 << 29) / u; c3[na] = (1 << 29) / u; }
            }
        }
        na++;
    }
    if (nabs_out) *nabs_out = na;
}

static void setup_fcfg_map(slot_t *s, const cgm_fcfg_t *fc)
{
    int m;
    long tab[24];
    memset(s->jsnum_of_keycode, 0xff, sizeof s->jsnum_of_keycode);
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
    memset(s->fcfg_abs_of_js, 255, sizeof s->fcfg_abs_of_js);
    memset(s->fcfg_ax_bits, 0, sizeof s->fcfg_ax_bits);
    memset(s->fcfg_corr_en, 0, sizeof s->fcfg_corr_en);
    s->fcfg_nabs = 0;
    /* USB_Table 在原厂 .bss 就是一块 24 字的扁平数组（0..11 按钮表、16..23 与四组方向轴号共用），
     * 逐字拷贝 fc->btn[0..23]（未填 token 处为 0）与原厂 GetJoystickConfig 写 USB_Table 完全一致。 */
    for (int i = 0; i < 24; i++) tab[i] = fc->btn[i];
    memcpy(s->fcfg_tab, tab, sizeof s->fcfg_tab);
    /* 逐成员接口查 EV_KEY 能力，并把该接口的 joydev 序号映射写进 keycode→RK 表。
     * ★ R591：pad_discover 仅在能力互补时合并成员，1拖2 两柄（0810:0001）各自
     *   独立成 pad/slot，不再在此处把两柄的 BTN_* 混成一张表。 */
    for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
        short jmap[1024];
        int fd = s->mfd[m];
        if (fd < 0) continue;
        build_joydev_map(fd, jmap, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        for (int code = BTN_MISC; code <= KEY_MAX && code < 1024; code++) {
            int jn = (code - BTN_MISC < 1024) ? jmap[code - BTN_MISC] : -1;
            if (jn < 0 || jn >= 24) continue;
            if (code - BTN_MISC < 1024) s->jsnum_of_keycode[code] = (short)jn;
            unsigned int rk = (unsigned int)tab[jn];
            if (!rk) continue;
            s->rk_by_keycode[code] |= rk;
        }
    }
    /* 轴表以主 fd（mfd[0]，即 joydev 为该 input 接口创建的 jsN 所对应的接口）为准 */
    if (s->mfd_n > 0 && s->mfd[0] >= 0) {
        build_joydev_map(s->mfd[0], NULL, s->fcfg_abs_of_js, &s->fcfg_nabs,
                         s->fcfg_corr_en, s->fcfg_corr_c0, s->fcfg_corr_c1,
                         s->fcfg_corr_c2, s->fcfg_corr_c3);
        if (s->fcfg_nabs > 64) s->fcfg_nabs = 64;
    }
    s->match = NULL;
    s->use_fcfg = 1;
    CGM_EV_TRACE(0x1e10u, (unsigned)(s->fcfg_nabs | ((unsigned)s->btn_n << 8)));
}

static void build_keycode_map(slot_t *s, const cgm_prof *pr)
{
    int i;
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
    s->use_fcfg = 0;
    if (pr != NULL) {
        /* ★ R586（官方 RetroArch autoconfig 语义：input_*_btn 的 N 是"设备按键序号"，
         *   不是 keycode —— docs.libretro.com/guides/controller-autoconfiguration 已核实）。
         *   61号铁证：0810:0001 被内核 hid-input 归为通用 joystick，12 个键的 keycode 是
         *   0x120..0x12b（BTN_JOYSTICK 命名空间）而非 0x130 区；官方 profile `Twin USB Joystick`
         *   （idx 366）b=2 a=1 y=3 x=0 l=6 r=7 l2=4 r2=5 描述的正是按键序号位置。
         *   旧实现用"位置 keycode 必须 == BTN_SOUTH"去校验 profile ⇒ 这类设备全部误判错位丢弃。 */
        for (int slot = 0; slot < 12; slot++) {
            unsigned int rk = slot_rk[slot];
            int pos = pr->btn[slot];
            if (!rk || pos < 0 || pos >= s->btn_n) continue;
            int code = s->btn_code[pos];
            /* ★ R588：同一设备按键序号被多个槽位声明时（如 046d:c20b 官方行
             *   b=0 且 l2=0），按官方 autoconfig 语义该按键应同时触发两个输入 ⇒
             *   按位合并（|=），后写槽位不得覆盖先写槽位的 RK 位。 */
            map_at(s, code, rk);
        }
        /* dpad 按键序号（profile 用按钮声明方向时） */
        {
            int dpad_pos[4] = { pr->btn_up, pr->btn_dn, pr->btn_lf, pr->btn_rt };
            unsigned int dpad_rk[4] = { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT };
            for (i = 0; i < 4; i++) {
                int pos = dpad_pos[i];
                if (pos >= 0 && pos < s->btn_n) map_at(s, s->btn_code[pos], dpad_rk[i]);
            }
        }
    } else {
        /* 无 profile：标准 keycode 直映（只写给设备**实际拥有**的 keycode，避免把不存在的
         * 键码计入槽位占用而阻断位置兜底）。 */
        static const struct { int code; unsigned int rk; } d[] = {
            { BTN_SOUTH, RK_A }, { BTN_EAST, RK_B }, { BTN_NORTH, RK_X }, { BTN_WEST, RK_Y },
            { BTN_TL, RK_TL1 }, { BTN_TR, RK_TR1 }, { BTN_TL2, RK_TL2 }, { BTN_TR2, RK_TR2 },
            { BTN_SELECT, RK_SELECT }, { BTN_START, RK_START },
        };
        for (unsigned u = 0; u < sizeof d / sizeof d[0]; u++)
            if (btn_has(s, d[u].code)) map_at(s, d[u].code, d[u].rk);
    }
    /* 位置兜底补空：**仅限无 profile（pr == NULL）的设备**。
     * ★ R587 根因修复（62号真机铁证）：R586 让有 profile 的设备也跑本兜底，把 profile
     *   有意用轴扳机（l2_ax/r2_ax）留空的 l2/r2 槽当成"空槽"，把未声明的
     *   BTN_MODE(0x13c) → L2(0x100)、BTN_THUMBL(0x13d) → R2(0x200) 强填进去。
     *   62号 ts46647 实测：按摇杆键 THUMBL(0x13d) 冒出 R2 位 0x200。
     *   修复：profile 命中时只映射 profile 明确声明的槽位 + 下方标准 BTN_* 直映补空，
     *   位置兜底只在 `pr == NULL` 的纯序号设备（如无任何 profile 的 0x120 通用柄）启用。 */
    if (pr == NULL) {
        static const int default_slots[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 10, 11 };
        int occupied[12] = { 0 };
        for (int k = 0; k < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]); k++) {
            unsigned int rk = s->rk_by_keycode[k];
            for (int sl = 0; sl < 12; sl++) if (slot_rk[sl] && slot_rk[sl] == rk) occupied[sl] = 1;
        }
        int di = 0;
        for (int p = 0; p < s->btn_n; p++) {
            int code = s->btn_code[p];
            if (code_already_in_map(s, code)) continue;   /* 已有直映映射 */
            while (di < 10 && occupied[default_slots[di]]) di++;
            if (di >= 10) break;
            map_at(s, code, slot_rk[default_slots[di]]);
            occupied[default_slots[di]] = 1;
            di++;
        }
    }
    /* 标准 keycode 直映补空（绝不覆盖上面的位置映射结果） */
    {
        static const struct { int code; unsigned int rk; } fill[] = {
            { BTN_SOUTH, RK_A }, { BTN_EAST, RK_B }, { BTN_NORTH, RK_X }, { BTN_WEST, RK_Y },
            { BTN_TL, RK_TL1 }, { BTN_TR, RK_TR1 }, { BTN_TL2, RK_TL2 }, { BTN_TR2, RK_TR2 },
            { BTN_SELECT, RK_SELECT }, { BTN_START, RK_START },
            { BTN_DPAD_UP, RK_UP }, { BTN_DPAD_DOWN, RK_DOWN },
            { BTN_DPAD_LEFT, RK_LEFT }, { BTN_DPAD_RIGHT, RK_RIGHT },
        };
        for (unsigned u = 0; u < sizeof fill / sizeof fill[0]; u++)
            if (btn_has(s, fill[u].code) && !code_already_in_map(s, fill[u].code))
                map_at(s, fill[u].code, fill[u].rk);
    }
    {
        int n = 0;
        for (i = 0; i < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]); i++)
            if (s->rk_by_keycode[i]) n++;
        /* a=0x12 保留 n，bit16 表示 BTN_TR 有映射（供门禁/人工核对） */
        CGM_EV_TRACE(0x12u, (unsigned)(n | (s->rk_by_keycode[BTN_TR] ? 0x10000u : 0)));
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
#ifdef CGM_DIAG_TRACE_INPUT
    /* ★ R585 探针：slot 级合并后的 keyb / absb 全 32 位字（旧 0x14 探针漏了 word8/9，
     *   而 BTN_SOUTH..BTN_TR2 在 word8 末、BTN_* 主体在 word9 ⇒ 真机位图采样全零假象）。
     *   a = 0x1c00|wq（keyb 第 wq 字，wq<32），b = 完整 32 位字；仅打非零字。
     *   a = 0x1c80|wq（absb 第 wq 字），b = 完整 32 位字；仅打非零字。 */
    for (int wq = 0; wq < (int)BITS_TO_LONGS(KEY_MAX + 1) && wq < 32; wq++)
        if (keyb[wq]) CGM_EV_TRACE(0x1c00u | (unsigned)wq, (unsigned)keyb[wq]);
    for (int wq = 0; wq < (int)BITS_TO_LONGS(ABS_MAX + 1) && wq < 32; wq++)
        if (absb[wq]) CGM_EV_TRACE(0x1c80u | (unsigned)wq, (unsigned)absb[wq]);
#endif
    /* 能力对齐（含 R574 keycode 级校验） */
    const cgm_prof *pr = match_prof(id.vendor, id.product, s->pad.name);
    int hat_need = (pr && (pr->hat_up || pr->hat_dn || pr->hat_lf || pr->hat_rt));
    int hat_have = has_bit(absb, ABS_HAT0X) || has_bit(absb, ABS_HAT0Y);
    int ax_need = (pr && (pr->ax_up || pr->ax_dn || pr->ax_lf || pr->ax_rt || pr->ax_l2 || pr->ax_r2));
    int ax_have = s->axis.ax_n > 0;
    int btn_have = s->btn_n > 0;
    int keycode_ok = (pr == NULL) || btn_codes_aligned(pr, s->btn_code, s->btn_n);
    /* ★ R586：profile 命中即采用（序号位置映射本身不依赖 keycode 命名空间）。
     *   aligned 仅作观测记录：2=能力齐全且 keycode 序也吻合，1=可用，0=keycode 命名空间不符
     *   但序号位置映射仍按官方语义生效（61号 0810:0001 Twin USB Joystick 即此）。 */
    /* ★ R586b：采用 profile 的通用前提（非型号判据）—— profile 声明的最大按键序号
     *   必须小于设备实际按键数（序号位置存在）。满足即按官方序号位置语义映射，
     *   与设备 keycode 命名空间无关（61号 0810:0001 12 键、Twin USB profile max=11 满足）。
     *   若序号越界（设备键数少于 profile 声明的序号）说明布局规模不符 ⇒ 不套用其键位序号，
     *   退回 keycode 直映 + 位置兜底（其 hat/轴语义也不套用，防半张表错配）。 */
    if (pr && (!btn_have || pr_max_pos(pr) >= s->btn_n))
        pr = NULL;
    if (pr && keycode_ok && (!hat_need || hat_have) && (!ax_need || ax_have))
        s->aligned = 2;
    else if (pr)
        s->aligned = 1;
    else
        s->aligned = 0;
    s->match = pr;
    /* ★ R587：原厂出厂内建标定表（joystick.zip）优先于第三方序号 profile。
     * 只在查到非空表时启用；查不到（joystick.zip 无此 VID_PID_VER / VID_PID）则完全走下方 controller_db。 */
    {
        const cgm_fcfg_t *fc = fcfg_lookup(id.vendor, id.product, id.version);
        if (fc != NULL) {
            setup_fcfg_map(s, fc);
            pr = NULL;   /* fcfg 模式下 profile 名不参与方向/扳机分支（match=NULL 保证） */
        } else {
            build_keycode_map(s, pr);
        }
    }
    s->state = ST_READY;
    CGM_EV_TRACE(0x1e01u, 0x591u);   /* R591 构建标识：真机 trace 机械核对 */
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
static unsigned int keycode_rk(const slot_t *s, int code);
static void recompute_key(slot_t *s);
static void pad_sync(int slot, int with_axes);
static void pad_sync(int slot, int with_axes)
{
    slot_t *s = &g_slots[slot];
    if (s->fd < 0 || s->state != ST_READY) return;
    /* ★ R585：保持 R578b diff 合并语义（错过的 press 置位、错过的 release 清位），
     *   但只作用于 key_key 组，且键码 -> RK 位与事件流完全同一函数 keycode_rk
     *   （旧实现 EVIOCGKEY 只查 rk_by_keycode，不查兜底 ⇒ 命中 profile 但 BTN_DPAD_*
     *    不在 profile 序号表时，内核态查询这一路也拿不到方向位）。 */
    {
        unsigned int cur = 0;
        unsigned long merged[BITS_TO_LONGS(KEY_MAX + 1)];
        int m;
        memset(merged, 0, sizeof merged);
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            int i, w;
            if (fd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            /* ★ R585b（60号真机 + kernel v4.4 drivers/input/evdev.c 官方源码双证）：
             *   EVIOCGKEY 成功经 bits_to_user() 返回**字节数 len**（真机实测 ret=96），
             *   旧写 `== 0` ⇒ 本段在真机 4082 次调用里**一次都没执行过**，EVIOCGKEY
             *   当前态校准完全失效（漏按/漏松/瞬态全靠事件流，丢事件即卡键或丢键）。
             *   判据改 ret >= 0（负数才是 -EFAULT/-ENOMEM 失败）。 */
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) >= 0) {
                for (i = 0; i <= KEY_MAX; i++)
                    if (has_bit(keyb, i))
                        cur |= keycode_rk(s, i);
                for (w = 0; w < (int)BITS_TO_LONGS(KEY_MAX + 1) && w < 32; w++)
                    merged[w] |= keyb[w];
            }
        }
#ifdef CGM_DIAG_TRACE_INPUT
        /* 内核当前按下键位（全 32 位字，按字变化才打）：a = 0x1d00|wq, b = keyb[wq]。
         * 直接回答"面键/方向键在 EVIOCGKEY 里到底有没有位"。 */
        for (int wq = 0; wq < (int)BITS_TO_LONGS(KEY_MAX + 1) && wq < 16; wq++) {
            unsigned int v32 = (unsigned int)merged[wq];
            if (!s->last_key_init || v32 != s->last_kb[wq]) {
                s->last_kb[wq] = v32;
                if (v32) CGM_EV_TRACE(0x1d00u | (unsigned)wq, v32);
            }
        }
#endif
        s->key_key |= cur;
        s->key_key &= ~(s->sync_key & ~cur);
        s->sync_key = cur;
        recompute_key(s);
    }
    /* ★ R585b：轴 / hat 当前态回写**只在 SYN_DROPPED 重同步（with_axes=1）时执行**。
     *   依据 kernel.org 官方 event-codes.html：
     *     "The input protocol is a stateful protocol. Events are emitted only when
     *      values of event codes have changed." —— 方向（hat/轴）由事件流按值维护；
     *     SYN_DROPPED 的官方处理才是 "...query the device (using EVIOCG* ioctls)
     *     to obtain its current state"。
     *   60号根因：每帧对轴/hat 做 EVIOCGABS 回写，hat value==0 会把刚置上的方向位清掉，
     *   方向位在到达 ReadJoystickProc 之前就没了（60号 K 位域方向位 0 次、而 hat 事件
     *   大量流入）。改掉每帧回写同时每 slot 每帧省掉 ~8 次 ioctl（含成员 fd 重复查询）。 */
    if (with_axes) {
        int a, m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            if (fd < 0) continue;
            for (a = 0; a < s->axis.ax_n; a++) {
                struct input_absinfo ai;
                struct input_event e;
                if (ioctl(fd, EVIOCGABS(s->axis.ax_code[a]), &ai) < 0) continue;
#ifdef CGM_DIAG_TRACE_INPUT
                {
                    unsigned int idx = (unsigned)s->axis.ax_code[a] & 0x3fu;
                    if (!s->last_axv_init || s->last_axv[idx] != ai.value) {
                        s->last_axv[idx] = ai.value;
                        CGM_EV_TRACE(0x1f00u | (unsigned)s->axis.ax_code[a],
                                     (unsigned)(ai.value & 0xffff));
                    }
                }
#endif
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
#ifdef CGM_DIAG_TRACE_INPUT
    /* 探针：evdev 最终位域变化即报（tag a=0x1e00|slot 低4位, b=s->key），
     * 与 ReadJoystickProc 的 K 行对照，直接区分"evdev 算出没算出"与"上游是否传上去"。 */
    if (!s->last_key_init || s->key != s->last_key) {
        CGM_EV_TRACE(0x1e00u | (unsigned)(slot & 0xful), (unsigned)s->key);
        s->last_key = s->key; s->last_key_init = 1;
    }
    if (!s->last_axv_init) s->last_axv_init = 1;
    /* 纯观测（不写回）：每 64 次 poll 查一次 hat 当前态值，验证内核快照值与事件值的关系 */
    {
        static unsigned poll_ticks[4];
        unsigned tk = ++poll_ticks[slot & 3];
        if ((tk & 0x3fu) == 1u) {
            unsigned short hc[2] = { ABS_HAT0X, ABS_HAT0Y };
            for (int h = 0; h < 2; h++) {
                struct input_absinfo ai;
                memset(&ai, 0, sizeof ai);
                if (ioctl(s->fd, EVIOCGABS(hc[h]), &ai) >= 0)
                    CGM_EV_TRACE(0x1e80u | (unsigned)hc[h] | ((unsigned)(slot & 3u) << 8),
                                 (unsigned)(ai.value & 0xffffu));
            }
        }
    }
#endif
}

/* ---------------- 事件应用 ---------------- */
static unsigned int map_fallback_key(int code)
{
    switch (code) {
    case BTN_SOUTH:      return RK_A;
    case BTN_EAST:       return RK_B;
    case BTN_NORTH:      return RK_X;   /* R585c 修正：项目口径 y(slot2=BTN_NORTH)->0x1000 */
    case BTN_WEST:       return RK_Y;   /*          x(slot3=BTN_WEST) ->0x8000（见文件头注释与门禁） */
    case BTN_TL:         return RK_TL1;
    case BTN_TR:         return RK_TR1;
    case BTN_TL2:        return RK_TL2;
    case BTN_TR2:        return RK_TR2;
    case BTN_SELECT:     return RK_SELECT;
    case BTN_START:      return RK_START;
    case BTN_DPAD_UP:    return RK_UP;
    case BTN_DPAD_DOWN:  return RK_DOWN;
    case BTN_DPAD_LEFT:  return RK_LEFT;
    case BTN_DPAD_RIGHT: return RK_RIGHT;
    default:             return 0;
    }
}

/* 键码 -> RK 位（两路同一函数：事件流 EV_KEY 与 pad_sync 的 EVIOCGKEY 当前态共用） */
static unsigned int keycode_rk(const slot_t *s, int code)
{
    unsigned int hit = 0;
    if (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]))
        hit = s->rk_by_keycode[code];
    /* ★ R587：use_fcfg 模式下按键位**完全由原厂表**决定，不再叠加 map_fallback_key
     *   （否则表里写 "0" 明确不映射的键会被兜底复活成面键，违背原厂标定）。 */
    if (!hit && !s->use_fcfg) hit = map_fallback_key(code);
    return hit;
}

/* joydev_correct 1:1（kernel v4.4 drivers/input/joydev.c，值域夹取 [-32767, 32767]） */
static int fcfg_joydev_correct(const slot_t *s, int na, int value)
{
    if (s->fcfg_corr_en[na]) {
        value = (value > s->fcfg_corr_c0[na])
              ? ((value < s->fcfg_corr_c1[na]) ? 0 : ((s->fcfg_corr_c3[na] * (value - s->fcfg_corr_c1[na])) >> 14))
              : ((s->fcfg_corr_c2[na] * (value - s->fcfg_corr_c0[na])) >> 14);
    }
    if (value < -32767) value = -32767;
    if (value > 32767) value = 32767;
    return value;
}

/* 原厂 ReadUSBJoy @0xc400..0xc594 四组方向轴解码（机器码逐条核对）：
 *   命中 0x44/0x4c → 清 ~0x50，< -0x58ef 置 0x10(UP)，> 0x58ef 置 0x40(DOWN)；
 *   命中 0x40/0x48 → 清 ~0xa0，< -0x58ef 置 0x80(LEFT)，> 0x58ef 置 0x20(RIGHT)；
 *   0x50/0x58 → 清 ~0x5000，0x1000/0x4000；0x54/0x5c → 清 ~0xa000，0x8000/0x2000。
 *   四组顺序与工厂 if/else-if 链一致（前组命中后不再落后续组，方向位互斥清自己的掩码）。
 *   方向基线（未按方向时的保留位）由 `base_keep` 给出：事件流传入 s->key_ax、EVIOCGKEY/pad_sync
 *   全量重算时从 0 重算，避免旧方向残留。 */
static void fcfg_axis_apply(slot_t *s, int abs_code, int raw_val, unsigned int *statep)
{
    int na = -1;
    for (int j = 0; j < s->fcfg_nabs; j++) {
        if (s->fcfg_abs_of_js[j] == abs_code) { na = j; break; }
    }
    if (na < 0 || na >= 64) return;
    int num = na;   /* js_event.number == joydev absmap 序号 == na */
    int val = fcfg_joydev_correct(s, na, raw_val);
    const long *t = s->fcfg_tab;
    unsigned int mine = 0;
    /* 先判定本轴属于四组中的哪一组（工厂 0xc414..0xc470 先 UD 后 LR 后组3 组4 的顺序），
     * 算出本轴自己的方向贡献；组内多个轴（如 ABS_Y=轴1 与 HAT0Y=轴5）取并集再汇总，
     * 防止 hat 回中事件把仍推着摇杆的方向抹掉。 */
    if (num == t[17] || num == t[19])
        mine = (val < -0x58ef) ? 0x10u : ((val > 0x58ef) ? 0x40u : 0u);
    else if (num == t[16] || num == t[18])
        mine = (val < -0x58ef) ? 0x80u : ((val > 0x58ef) ? 0x20u : 0u);
    else if (num == t[20] || num == t[22])
        mine = (val < -0x58ef) ? 0x1000u : ((val > 0x58ef) ? 0x4000u : 0u);
    else if (num == t[21] || num == t[23])
        mine = (val < -0x58ef) ? 0x8000u : ((val > 0x58ef) ? 0x2000u : 0u);
    s->fcfg_ax_bits[na] = mine;
    unsigned int acc = 0;
    for (int j = 0; j < s->fcfg_nabs && j < 64; j++) acc |= s->fcfg_ax_bits[j];
    *statep = acc;
}

/* hat 位计算：返回 set / clr（互斥清两位，value==0 同时清该轴两位） */
static void hat_bits(unsigned short code, int value, unsigned int *setp, unsigned int *clrp)
{
    unsigned int set = 0, clr = 0;
    if (code == ABS_HAT0Y) {
        clr = RK_UP | RK_DOWN;
        if (value < 0) set = RK_UP;
        else if (value > 0) set = RK_DOWN;
    } else if (code == ABS_HAT0X) {
        clr = RK_LEFT | RK_RIGHT;
        if (value < 0) set = RK_LEFT;
        else if (value > 0) set = RK_RIGHT;
    }
    *setp = set; *clrp = clr;
}

static void recompute_key(slot_t *s)
{
    s->key = s->key_key | s->key_hat | s->key_ax | s->key_stick;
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

    if (ev->type == EV_KEY) {
        hit = keycode_rk(s, (int)ev->code);
        if (hit) {
            if (ev->value != 0) s->key_key |= hit;
            else                s->key_key &= ~hit;
            recompute_key(s);
        }
        return;
    }
    if (ev->type != EV_ABS) return;

    if (s->use_fcfg) {
        fcfg_axis_apply(s, (int)ev->code, ev->value, &s->key_ax);
        recompute_key(s);
        return;
    }

    /* hat 一律走独立来源 key_hat（官方值域 -1/0/+1，kernel.org event-codes）。
     * 旧实现在 value==0 时把两位都清，会把其它来源（按键/轴）的方向位一起清掉。 */
    if (ev->code == ABS_HAT0X || ev->code == ABS_HAT0Y) {
        unsigned int set = 0, clr = 0;
        hat_bits(ev->code, ev->value, &set, &clr);
        s->key_hat = (s->key_hat & ~clr) | set;
        recompute_key(s);
        return;
    }

    /* 轴扳机 l2_ax/r2_ax：无论 profile 是否声明 hat 都生效（60号 slot1 的 ABS_Z/RZ 即此，
     * 旧实现被 hat 分支挡在门外 ⇒ L2/R2 位恒 0）。 */
    {
        int trig_done = 0;
        if (p != NULL && (p->ax_l2 || p->ax_r2)) {
            int d = axis_dense(&s->axis, ev->code);
            if (d >= 0 && s->axis.cal[d][0] >= 0) {
                long dv = (long)ev->value - s->axis.cal[d][0];
                int f = s->axis.cal[d][1];
                int r2 = ax_eval(p->ax_r2, d, dv, f);
                int l2 = ax_eval(p->ax_l2, d, dv, f);
                unsigned int set = 0, clr = 0;
                if (r2 > 0) set |= RK_TR2; else if (r2 < 0) clr |= RK_TR2;
                if (l2 > 0) set |= RK_TL2; else if (l2 < 0) clr |= RK_TL2;
                if (set || clr) {
                    s->key_ax = (s->key_ax | set) & ~clr;
                    recompute_key(s);
                    trig_done = 1;
                }
            }
        }
        /* profile 方向轴映射（仅当 profile 不用 hat 作方向）：写 key_ax 组 */
        if (p != NULL && !(p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt)) {
            int d = axis_dense(&s->axis, ev->code);
            if (d >= 0 && s->axis.cal[d][0] >= 0 &&
                (p->ax_up || p->ax_dn || p->ax_lf || p->ax_rt)) {
                int c = s->axis.cal[d][0];
                int f = s->axis.cal[d][1];
                long dv = (long)ev->value - c;
                unsigned int set = 0, clr = 0;
                struct { int spec; unsigned int bit; } axes[4] = {
                    { p->ax_up, RK_UP }, { p->ax_dn, RK_DOWN },
                    { p->ax_lf, RK_LEFT }, { p->ax_rt, RK_RIGHT },
                };
                for (int i = 0; i < 4; i++) {
                    int r = ax_eval(axes[i].spec, d, dv, f);
                    if (r > 0) set |= axes[i].bit;
                    else if (r < 0) clr |= axes[i].bit;
                }
                s->key_ax = (s->key_ax | set) & ~clr;
                recompute_key(s);
                return;
            }
        }
        (void)trig_done;
        /* 兜底左摇杆方向：设备无 hat 方向、也无 profile 方向轴映射时，ABS_X/ABS_Y 决定
         * 方向位（仅写自己的 key_stick 组，不触碰 key_hat/key_key，多源互不覆盖）。
         * 依据：60号真机 slot0 唯一流入的事件就是 ABS_X/ABS_Y（值 0/127/255 满量程摆动），
         * 而旧 map_fallback 完全不含轴方向 ⇒ 该设备方向恒 0。 */
        if (ev->code == ABS_X || ev->code == ABS_Y) {
            /* ★ R586：profile 已声明方向源（hat 或方向轴）时，方向由 profile 路径管，
             *   不再叠加 key_stick（菜单用 == 单值判断，多源叠加会产生组合位使菜单失灵）。
             *   无 profile（或 profile 无方向声明）时才启用摇杆方向兜底。 */
            int prof_has_dir = (p != NULL) && (p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt
                                              || p->ax_up || p->ax_dn || p->ax_lf || p->ax_rt);
            if (!prof_has_dir) {
                int d = axis_dense(&s->axis, ev->code);
                if (d >= 0) {
                    int c = s->axis.cal[d][0];
                    long dv = (long)ev->value - c;
                    long th = (long)s->axis.cal[d][1] * 4;
                    if (th < 1) th = 1;
                    unsigned int set = 0, clr = 0;
                    if (ev->code == ABS_X) {
                        clr = RK_LEFT | RK_RIGHT;
                        if (dv < -th) set = RK_LEFT;
                        else if (dv > th) set = RK_RIGHT;
                    } else {
                        clr = RK_UP | RK_DOWN;
                        if (dv < -th) set = RK_UP;
                        else if (dv > th) set = RK_DOWN;
                    }
                    s->key_stick = (s->key_stick & ~clr) | set;
                    recompute_key(s);
                }
            }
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
    /* ★ R589（拔插重连根因修复）：旧实现 hotplug_drain 只在 poll 的 slot0 里调用，
     *   而 poll 只在 cgm_evdev_ready 为真时被 ReadUSBJoy 调用。设备拔出 ⇒ slot_release
     *   (ST_IDLE) 后，重插时 cgm_evdev_ready 先调 cgm_evdev_open，但 open 从不 drain
     *   inotify ⇒ g_hotplug_epoch 不增 ⇒ topology_changed() 恒假 ⇒ 不重扫 ⇒ 新设备
     *   永远发现不了 ⇒ ready 恒假 ⇒ ReadUSBJoy 回退原厂 jsN 兜底 (GetJoystickConfig)
     *   ⇒ QEMU 实测每条重插必现 SIGSEGV @0x0（真机拔插重启同源）。
     *   修：open 自身也 drain（非阻塞、幂等），任何 slot 的 open 尝试都能感知热插事件。 */
    hotplug_ensure();
    hotplug_drain();
    {
        int did_scan = 0;
        if (topology_changed()) {
            pad_discover();
            g_discovered_epoch = g_hotplug_epoch;
            g_recheck_miss = 0;
            did_scan = 1;
            CGM_EV_TRACE(CGM_EV_RESCAN, (unsigned)slot);
        } else if (s->state == ST_IDLE) {
            /* ★ R587 根因修复（62号真机：手柄轮询线程内 109 次全量重扫）：
             *   旧条件 `!any_free`（其中 any_free = 存在未被占用的 pad）逻辑写反——
             *   当 g_pads 里所有手柄都已被 slot0/slot1 占用时 any_free=0 ⇒ !any_free=1 ⇒
             *   **空闲 slot2/3 每 ~0.45–1.0s 重新执行一次全量 pad_discover()**（遍历
             *   /sys/class/input + 大量 readlink + 逐个 open event0..3 做 EVIOCGBIT + close），
             *   62号实测共 111 次 RESCAN(slot2)、109 次 event0 NOT_PAD、单次扫描 75–170ms，
             *   全部发生在 ReadJoystickThread 轮询调用栈里，直接阻塞手柄输入采集。
             *   官方机制（udev / RetroArch udev_joypad）：设备发现由 udev/inotify 热插拔事件驱动。
             *   现改为：
             *     ① 若 g_pads 中**已有未被任何槽位占用的手柄**，直接交给下方 slot_alloc 打开，不扫描；
             *     ② 若无空闲手柄（例如 inotify watch 建立前设备已插入），只在开机早期允许
             *        最多 3 次、间隔 >=2 秒的有界补扫；连续 3 次补扫仍无新增手柄即彻底停止轮询扫描，
             *        此后**只响应 inotify 热插拔（topology_changed）或设备拔出释放事件**再扫。 */
            int any_free = 0;
            for (int p = 0; p < g_pad_n; p++)
                if (pad_taken_by(&g_pads[p]) < 0) { any_free = 1; break; }
            if (!any_free && g_recheck_miss < 3) {
                time_t now = time(NULL);
                if (g_last_recheck == 0 || (now - g_last_recheck) >= 2) {
                    g_last_recheck = now;
                    int prev_pad_n = g_pad_n;
                    pad_discover();
                    g_discovered_epoch = g_hotplug_epoch;
                    did_scan = 1;
                    g_recheck_miss++;
                    CGM_EV_TRACE(CGM_EV_RESCAN, (unsigned)slot);
                    (void)prev_pad_n;
                }
            }
        }
        if (s->state == ST_IDLE) {
            int fd = slot_alloc(slot);
            if (fd < 0) {
                /* SKIP 只在本次确实做过发现/扫描后仍无可用 pad 时打一条；
                 * 空闲 slot 从未扫描则不打，保持 skip <= scan 的机制不变量。 */
                if (did_scan && !g_skip_logged[slot]) { g_skip_logged[slot] = 1; CGM_EV_TRACE(CGM_EV_SKIP_BACKOFF, slot); }
                {
                    /* ★ R580d（58号写盘量）：NOFREE 每次 open 失败都打（slot2/3
                     *   空闲循环 ⇒ 每秒 ~130 条）⇒ 每槽每秒 1 条节流。 */
                    static time_t g_nofree_last[4];
                    time_t now2 = time(NULL);
                    if (g_nofree_last[slot] == 0 || (now2 - g_nofree_last[slot]) >= 1) {
                        g_nofree_last[slot] = now2;
                        CGM_EV_TRACE(CGM_EV_NOFREE, slot);
                    }
                }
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
#ifdef CGM_DIAG_TRACE_INPUT
    /* ★ R587：手柄采集间隔停滞探针（tag='P'，a=slot，b=两次 poll 的墙钟间隔 ms）。
     * 不做次数上限，只按"间隔 >100ms 且距上次报警 >=250ms"节流 ⇒ 正常 15ms 轮询 0 条日志，
     * 一旦发生 200ms / 3s / 10s 的采集阻塞，立即在 trace 里留下精确毫秒数与起始时刻。 */
    {
        static unsigned s_prev_ms[4];
        static unsigned s_last_warn_ms[4];
        struct { long s; long ns; } ts;
        if (clock_gettime(CLOCK_MONOTONIC, (void *)&ts) == 0) {
            unsigned now = (unsigned)(ts.s * 1000u + (unsigned)(ts.ns / 1000000));
            if (s_prev_ms[slot] != 0) {
                unsigned dt = now - s_prev_ms[slot];
                if (dt > 100u && (now - s_last_warn_ms[slot]) >= 250u) {
                    CGM_EV_TRACE(0x50000000u | (unsigned)slot, dt);
                    s_last_warn_ms[slot] = now;
                }
            }
            s_prev_ms[slot] = now;
        }
    }
#endif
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
        /* ★ R585：删除"主 fd 预探 read(16) + pending"段。
         *   根因（60号真机 + 源码逐行核实）：fd 为 O_NONBLOCK，队列无数据时 read 返回 -1
         *   且 errno=EAGAIN；旧 if/else 链对 `n<0` 只判 ENODEV/EIO，EAGAIN 落进 else ⇒
         *   把**未初始化的栈变量 one** 当有效事件写进 s->pending 并置 has_pending=1，
         *   随后在批量循环里被当作真实事件 ev_apply 并打 KEYEVENT —— 于是出现
         *   `read ret=-1` 后紧跟 KEYEVENT（0x6b2a4255 等栈垃圾）、同一值反复重放。
         *   移除检测保留 fstat（st_rdev 变化/EBADF 即设备已释放），read 的 ENODEV/EIO
         *   仍在下方批量循环内处理。 */
        if (!removed) {
            if (fstat(s->fd, &st_now) < 0) removed = 1;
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
                n = read(cur, batch, sizeof batch);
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
                                pad_sync(slot, 1);
                                resynced = 1;
                                CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)((slot << 8) | 0x01u));
                            }
                            continue;   /* 丢弃区间内的事件一律不应用 */
                        }
                        /* ★ R576：DIAG 记录事件内容（type/code/value），真机可见流过的事件 */
                        /* ★ R585：旧编码 (type<<16)|(code<<8)|(value&0xff) 对 code>=0x100 的
                         *   bit8 与 type 的 bit0 碰撞（BTN_TL 0x136 被解成 0x36=54 键盘键）。
                         *   改：a = 0x1b00 | type（低 8 位为 type），
                         *       b = (code & 0xffff)<<16 | (value & 0xffff)（value 取低 16 位符号数） */
                        CGM_EV_TRACE(0x1b00u | ((unsigned)e->type & 0xffu),
                            (((unsigned)e->code & 0xffffu) << 16) | ((unsigned)e->value & 0xffffu));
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
    pad_sync(slot, 0);
    return (int)s->key;
}
