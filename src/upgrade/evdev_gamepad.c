/* ============================================================
 * evdev_gamepad.c —— 目的 2 升级②：evdev 自适应手柄（**全量库、自动匹配、零手工**）
 *
 * ── 用户要求（2026-10-22）────────────────────────────────────
 * 「把整个全量驱动都放到原厂对应的驱动文件夹中，绝对不能采用每次新增每次新加的模式。
 *   用户水平有限，手柄种类繁多，不可能设计手动添加驱动文件这种反人类操作。」
 * ⇒ 口径：
 *   ① 全量库随卡发布：`/sdcard/cubegm/controller_db.txt`
 *      = RetroArch 官方 `udev/` autoconfig 全量合并表（**426 条**，377 条带 vid/pid），
 *      由 `tools/build_controller_db.py` 从官方 `autoconfig.zip` 生成；
 *   ② 设备端**自动匹配**：(vid,pid) 精确 → device name 子串回退；命中即用，无任何手工步骤；
 *   ③ 匹配不到也不残废：走"兜底映射"（BTN_SOUTH/EAST/NORTH/WEST + hat0/轴 的顺序映射）。
 *
 * ── 为什么不用原厂 `joystick.zip` ─────────────────────────────
 * 原厂表按 `VID_PID` 命名、每设备一个 24 项定长表，**新增设备必须手工加一条**
 * ⇒ 与本条用户要求直接冲突。原厂 zip 保持只读，本模块另读 `controller_db.txt`。
 *
 * ── 上游数据格式（已核实 docs.libretro.com/guides/controller-autoconfiguration）
 *   input_vendor_id / input_product_id 是**十进制**；`input_b_btn="N"` 里的 N 是
 *   **该设备按键的序号**（按 keycode 升序枚举，非 keycode 本身）；
 *   方向键两种：hat（`input_up_btn="h0up"`）或轴（`input_up_axis="-1"`）；轴写 `+N`/`-N`。
 *
 * ── RetroPad → rkgame 位域（**按位置映射**，与 SNES 布局一致）
 *   b(South)→A(0x2000)  a(East)→B(0x4000)  y(West)→X(0x1000)  x(North)→Y(0x8000)
 *   l→TL1(0x400)  r→TR1(0x800)  l2→TL2(0x100)  r2→TR2(0x200)
 *   select→0x1  start→0x8  up→0x10  down→0x40  left→0x80  right→0x20
 *   （rkgame 侧位定义来自 buttontoi.c，逐位核对）
 *
 * ── 与 1:1 的张力 ───────────────────────────────────────────
 * 属"有意偏离"，默认不编入；合入点见 report/L4-evdev-sram-design.md §8.4。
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
#include <sys/stat.h>   /* R518：fstat 校验设备是否仍在（热插拔） */
#include <sys/inotify.h> /* R568：事件驱动热插拔 —— 取代每帧 opendir/readdir 全量扫描 */
#include <linux/input.h>
#include <time.h>   /* time() —— cgm_evdev_open 失败退避的时间源（工厂侧已有此符号，不触「单侧未建模」门禁） */

/* ★ R545：诊断版专用探针 —— 把 evdev **设备管理决策**写进 trace.log（IOEV tag=E）。
 *   为什么需要：交付版只有 RARCH_LOG（仅 stdout，设备上不可见）；用户真机实测
 *   "1拖2 的 2 号缺 LR / 拔插后失效"时，**没有任何日志**可查设备扫描过程。
 *   本探针只在 -DCGM_DIAG_TRACE_INPUT（build_diag.sh）下编译，交付版零成本。
 *   a = 事件码, b = 携带值（见 CGM_EV_ 定义）。 */
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);
#define CGM_EV_TRACE(code, val) cgm_probe_io('E', (unsigned)(code), (unsigned)(val))
#else
#define CGM_EV_TRACE(code, val) ((void)0)
#endif
#define CGM_EV_SCAN       0x01u   /* 发起一次扫描；val = slot */
#define CGM_EV_SKIP_BACKOFF 0x02u /* 因退避跳过；val = slot */
#define CGM_EV_RESCAN     0x03u   /* 检测到 /dev/input 变化 ⇒ 立即重扫；val = slot */
#define CGM_EV_NOT_PAD    0x04u   /* 节点不是手柄；val = event 序号 */
#define CGM_EV_OWNED      0x05u   /* 设备已被别的 slot 持有而跳过；val = (owner<<8)|event序号 */
#define CGM_EV_OPENED     0x06u   /* 已打开；val = (slot<<16)|(event序号<<8)|btn_n */
#define CGM_EV_NOFREE     0x07u   /* 扫描完本 slot 无设备；val = slot */
#define CGM_EV_REMOVED    0x08u   /* 设备被拔（fstat/ENODEV）；val = slot */
#define CGM_EV_VER        0x09u   /* 打开时的 id.version（1拖2 两口 0x100/0x110 判别证据）；val = word 版本 */
#define CGM_EV_DROPPED    0x0au   /* 收到 EV_SYN/SYN_DROPPED 并以 EVIOCGKEY/EVIOCGABS 重同步；val = slot */
#define CGM_EV_DRAINED    0x0bu   /* 本次 poll 排空事件数（诊断计数）；val = (slot<<8)|count */
/* ★ R570（治愈「穷举试错死循环」）：识别指纹真机可见观测。
 *   此前「每 slot 命中哪个 profile + vid:pid」只走 RARCH_LOG → vfprintf(stdout) → 串口，
 *   真机 trace.log 里 [evdev] 行 = 0 条（52 号铁证），44~52 号每轮都缺这块决定性数据，
 *   只能靠 K/k 位域盲猜，才造成反复试错。这三个事件走 CGM_EV_TRACE（IOEV tag=E），
 *   真机 DIAG 版 trace.log 直达：下一轮即可据 vid:pid+profile index 一次定位。 */
#define CGM_EV_VIDPID     0x0cu   /* 打开时的 vid:pid；val = (vid<<16)|pid */
#define CGM_EV_PROFILE    0x0du   /* 命中的 profile 下标；val = 0..(n-1)，兜底匹配失败 = 0xffff */
#define CGM_EV_DBCOUNT    0x0eu   /* db 载入条数；val = g_prof_n（0 = 打开失败/空） */
/* ★ R571：hotplug_drain 每排空一个 inotify 事件批次 epoch++ 即打一条。
 *   给 QEMU 门禁一个机制级上界：扫描只允许发生在「首帧」或「epoch 变化」⇒
 *   scan_n <= 4*(1+epoch_n)。此计数由产品自身机制产生，门禁不引入经验常数。 */
#define CGM_EV_HOTPLUG_EPOCH 0x0fu   /* inotify 事件批次 => hotplug_epoch++；val = 当前 epoch */

/* ★ userspace 的 <linux/input.h> 不提供内核私有宏（R250 首次编译即 5 个 error） */
#ifndef LONG_BITS
#define LONG_BITS (sizeof(long) * 8u)
#endif
#ifndef BITS_TO_LONGS
#define BITS_TO_LONGS(nr) (((nr) + LONG_BITS - 1u) / LONG_BITS)
#endif

/* ★ R569（51 号「db 未加载」根因 C，根治）：
 *   db 路径不再只写死 `/sdcard`。真机 SD 挂载点为 `/mnt/sdcard`
 *   （51 号 env mounts 铁证：/dev/mmcblk0p1 /mnt/sdcard，**没有** /sdcard 符号链接），
 *   而 QEMU 门禁能 PASS 是因为门禁脚本显式 `ln -sfn /mnt/sdcard /sdcard`。
 *   ⇒ 真机 load_db 拿 /sdcard 打不开 db ⇒ 426 条 profile 全废 → 兜底映射 → 按键不稳。
 *   根治：按优先级探测多个挂载点，拿到第一个存在即可。 */
#define CGM_DB_PATH_CANDIDATES \
    "/sdcard/cubegm/controller_db.txt", \
    "/mnt/sdcard/cubegm/controller_db.txt"
#define CGM_MAX_PROF  640
#define CGM_NAME_MAX  96

/* rkgame 位域（buttontoi.c 逐位核对） */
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
    unsigned short vid, pid;      /* 0 = 无 */
    char  name[CGM_NAME_MAX];
    int   btn[16];                /* 索引：0=b 1=a 2=y 3=x 4=l 5=r 6=l2 7=r2 8=l3 9=r3 10=sel 11=st；-1 无 */
    int   hat_up, hat_dn, hat_lf, hat_rt;   /* 0=无；1=hat0 */
    int   ax_up, ax_dn, ax_lf, ax_rt;       /* 带符号 dense 轴编码：sign*(dense+1)；0=无 */
    /* ★ R557（审计 E1/E2）：controller_db 426 条里 65 条 dpad 是**按键序号**（up=11 等）、
     *   95 条 L2/R2 只有**模拟扳机轴**（l2_ax=+2 等）。旧解析器两者全丢 ⇒ 这 143 条
     *   profile 不能完整生效。此处补字段，ev_apply 里补映射。 */
    int   btn_up, btn_dn, btn_lf, btn_rt;   /* dpad 以按键序号给出（-1=无） */
    int   ax_l2, ax_r2;                     /* 模拟扳机轴（编码同上；0=无） */
} cgm_prof;

/* ★ R323：g_prof 改运行时分配（里程碑内存预算纪律）。
 *   静态 cgm_prof[640]≈118KB 把 .bss 从 194,911 推到 321,515（+124KB），
 *   真机地址空间被 ~10MB 上限顶死 ⇒ 挤掉 menu.raw 解压配额 ⇒ UI 区域性缺失。
 *   新规：新增功能的内存只能用增量预算，不得挤占 M15 里程碑已验证的画像。
 *   load_db 时按实际行数 malloc；失败 ⇒ 0 条 profile（兜底映射仍可用）。 */
static cgm_prof *g_prof;
static int      g_prof_n;
static int      g_db_loaded;

static int g_fd[4] = { -1, -1, -1, -1 };
/* ★★★ R518：设备归属表（st_rdev）—— 同一条物理设备只归最低号 slot。
 *   0 = 空槽。拔出后由 cgm_evdev_revalidate() 清零，让新设备可重新占位。 */
static unsigned long long g_owner_rdev[4];
/* ★ R527：记录每个 slot 实际打开的 /dev/input/eventN，供诊断/端到端测试自证
 *   "产品打开的是不是我造的那台"。纯观测，不参与任何逻辑判断。 */
static char g_devpath[4][32];

static unsigned int g_key[4];
static int g_btn_code[4][64];     /* 序号 → keycode（官方 UDEV_NUM_BUTTONS=64） */
static int g_btn_n[4];
static const cgm_prof *g_match[4];

/* ★ R557（审计 E3）：**dense 轴序** —— 对齐 RetroArch udev_joypad.c 官方语义。
 *   官方在 udev_open_joystick 里按 `for (i = 0; i < ABS_MISC; i++)`（跳过 hat）把
 *   设备报出的绝对轴压成**稠密序号**（pad->axes_bind[i] = axes++），而
 *   `controller_db.txt` 里 `up_ax=-7` / `l2_ax=+2` 的 N 指的正是这个 dense 序号，
 *   **不是**裸 ABS code（两者仅在更低号轴全部存在时恰好相等）。
 *   旧代码把 0/1 硬编码成 ABS_X/ABS_Y ⇒ 9 条 `up_ax=-7` 类 profile 全丢（8BitDo 系）。
 *   这里照样维护 dense↔raw 双向映射，供 ev_apply 使用。
 *   g_ax_code[slot][d] = dense d 对应的 ABS code；g_ax_dense[slot][raw] = dense 序号。
 *   每 slot 最多 32 轴（与官方 NUM_AXES 一致）。 */
#define CGM_AX_N 32
static int g_ax_code[4][CGM_AX_N];      /* dense → ABS code；-1 = 无 */
static int g_ax_n[4];                   /* 本 slot dense 轴数 */
static unsigned char g_ax_dense[4][64]; /* raw ABS code(<64) → dense；255 = 无 */
/* 轴校准：[slot][dense] → {center, flat}；center<0 = 未校准。
 *   复用 R322 的中心/死区语义（静止值≠0 的根因防护），只是从"只认 X/Y"泛化到全部 dense 轴。 */
static int g_axis_cal[4][CGM_AX_N][2];

/* ★★★ R543（2026-12-15 真机实测根因）：**扫描级**变化检测，取代"按 slot 盲目退避"。
 *
 *   真机现象：同时接 1拖1 与 1拖2，1拖2 的 2 号手柄缺 L/R；拔插后再接均失效。
 *   QEMU 复现（tools/pnp_e2e_test.c dual 场景）：第 2 台插入后**没有任何 slot 打开它**，
 *   直到 ~1s 后才有 slot 退避到期去枚举 —— 且谁先到期谁抢到 slot0，槽位顺序错乱。
 *
 *   根因：R324 的退避是**按 slot** 的。slot1..3 在"设备还没插"时枚举失败 ⇒ 各自进入 1s 冷期。
 *   新设备插入后，必须等某个 slot 的冷期结束才会被枚举到 ⇒ 平均延迟 ~0.5s，最坏 1s；
 *   期间若再拔插，冷期又被刷新 ⇒ 永远接不住。这不是某个型号的问题，是即插即用链条的结构缺陷。
 *
 *   修法：退避只作用于「扫描」这个动作，且以「dev-input 目录」的变化为重扫信号：
 *     · 设备增删都会改 /dev/input 的 st_mtime/st_ctime（devtmpfs 创建/删除节点）；
 *     · 变了 ⇒ 立即重扫（不等退避）；没变 ⇒ 退避期内不扫（保留 R324 的防空转）。
 *   ⇒ 设备一插入就在下一帧被接住（≤15ms，即 ReadJoystickThread 的轮询周期）。 */
/* ★ R550c：指纹基线必须 per-slot。45 号铁证：slot0 同帧先扫描并把全局基线刷成
 *   当前集合，slot1 紧接调用时指纹"无变化"⇒ SKIP_BACKOFF ⇒ 第二台设备永不枚举，
 *   slot1 落 jsN 兜底并在 GetJoystickConfig 附近崩。改为每槽一份基线：
 *   任一空闲槽发现节点集合相对**自己上次扫描**有增减 ⇒ 重扫。 */
static unsigned  g_scan_gen;                     /* 每次真实扫描 +1（诊断用） */
static unsigned  g_slot_epoch[4];                /* R568：每槽已消费的 hotplug_epoch（取代 readdir 指纹基线） */
static int       g_dir_seen[4];                  /* 每槽是否已采过样 */
/* ★ R568（根治写风暴/重启）：inotify 事件驱动热插拔。
 *   旧实现每帧(15ms)×每空闲 slot 全量 opendir+readdir+closedir 扫描 /dev/input
 *   （4 slot × 67Hz = 268 次/秒目录遍历，再叠加 DIAG 每 IO 落日志 ⇒ 写风暴 + CPU 饥饿
 *   ⇒ 开机卡死重启 = 50 号症状）。根治：watch /dev/input 的 IN_CREATE/IN_DELETE/IN_ATTRIB，
 *   每帧只做一次非阻塞 read(inotify_fd)（无事件即 EAGAIN 零成本），有事件才触发一次真实枚举。
 *   依据：kernel inotify(7) man page；Android EventHub.cpp 同款 inotify_init+add_watch(IN_DELETE|IN_CREATE)。
 *   设备 ldc glibc 2.29 / 内核 4.4.143 均支持 inotify（自 2.6.13）。 */
static int g_inotify_fd = -1;
static int g_inotify_wd = -1;                      /* watch 描述符；<0 = 尚未挂上（/dev/input 未出现）或 IN_IGNORED 后待重挂 */
static int g_skip_logged[4];                       /* R568：每槽"无变化跳过"只在状态切换时打一条，禁止每帧刷屏 */
static unsigned g_hotplug_epoch = 0;               /* 每次 inotify 观察到变化 +1；>0 即需至少一次真实枚举 */

/* ---------------- 数据库 ---------------- */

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

/* "%20" → 空格（生成器只编码空格与 tab） */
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

/* ★ R559（±0 陷阱根治）：官方 autoconfig 语义 `±N`（N=0..7，0 合法）。
 *   atoi 会把 `-0`/`+0` 的符号丢掉 ⇒ 0 与"无轴"冲突。用 sign*(N+1) 编码：见 ev_apply */
static int cgm_ax_enc(const char *txt)
{
    int v = atoi(txt);
    if (txt == NULL || txt[0] == 0) return 0;
    if (txt[0] == '-') return (v == 0) ? -1 : v - 1;
    if (txt[0] == '+') return (v == 0) ? 1 : v + 1;
    return v > 0 ? v + 1 : 0;
}

/* ★ R569（根因 C）：跨挂载点解析 db 路径。
 *   优先 getenv("CGM_CTRL_DB")；否则按 CGM_DB_PATH_CANDIDATES 顺序探测第一个可打开的；
 *   全失败返回 NULL（load_db 走旧默认路径做最后兜底）。 */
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
    FILE *f;
    char line[512];
    int n = 0;
    const char *p = path ? path : db_path_resolve();
    if (g_db_loaded) return g_prof_n;
    g_db_loaded = 1;
    if (p == NULL) {
        RARCH_LOG("[evdev] db 无候选路径可用（将只用兜底映射）\n");
        return 0;
    }
    f = fopen(p, "r");
    if (f == NULL) {
        RARCH_LOG("[evdev] db 打开失败 %s（将只用兜底映射）\n", p);
        return 0;
    }
    /* ★ R323：按需分配 profile 表（原静态 640×184B≈118KB 挤占 .bss，真机
     *   地址空间敏感——R322 的 .bss +124KB 增量主要来源）。失败 ⇒ 兜底映射。 */
    g_prof = (cgm_prof *)malloc(sizeof(cgm_prof) * CGM_MAX_PROF);
    if (g_prof == NULL) {
        RARCH_LOG("[evdev] profile 表分配失败 %u B（将只用兜底映射）\n",
               (unsigned)(sizeof(cgm_prof) * CGM_MAX_PROF));
        fclose(f);
        return 0;
    }
    while (fgets(line, sizeof line, f) && n < CGM_MAX_PROF) {
        char *save = NULL, *tok;
        cgm_prof *p = &g_prof[n];
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        memset(p, 0, sizeof *p);
        p->btn[0] = p->btn[1] = p->btn[2] = p->btn[3] = -1;
        p->btn[4] = p->btn[5] = p->btn[6] = p->btn[7] = -1;
        p->btn[8] = p->btn[9] = p->btn[10] = p->btn[11] = -1;
        p->btn_up = p->btn_dn = p->btn_lf = p->btn_rt = -1;   /* R557 E1 */
        tok = strtok_r(line, " \r\n", &save);
        if (tok == NULL) continue;
        p->vid = hex4(tok);
        tok = strtok_r(NULL, " \r\n", &save);
        if (tok == NULL) continue;
        p->pid = hex4(tok);
        tok = strtok_r(NULL, " \r\n", &save);
        if (tok == NULL) continue;
        dec_name(tok, p->name, sizeof p->name);
        while ((tok = strtok_r(NULL, " \r\n", &save)) != NULL) {
            char *eq = strchr(tok, '=');
            int s;
            if (eq == NULL) continue;
            *eq = 0;
            /* ★ R557 E1：dpad 可以是 hat（h0up）、轴（up_ax=）或**按键序号**（up=11）。
             *   426 条里 65 条是按键序号（Bliss-Box / Xbox 360 Wireless Receiver 等），
             *   旧解析器只认 h0up ⇒ 这些 profile 的方向键被整体丢弃。 */
            if (!strcmp(tok, "up")) {
                if (!strcmp(eq + 1, "h0up")) p->hat_up = 1;
                else if (atoi(eq + 1) > 0) p->btn_up = atoi(eq + 1);
            }
            else if (!strcmp(tok, "dn")) {
                if (!strcmp(eq + 1, "h0down")) p->hat_dn = 1;
                else if (atoi(eq + 1) > 0) p->btn_dn = atoi(eq + 1);
            }
            else if (!strcmp(tok, "lf")) {
                if (!strcmp(eq + 1, "h0left")) p->hat_lf = 1;
                else if (atoi(eq + 1) > 0) p->btn_lf = atoi(eq + 1);
            }
            else if (!strcmp(tok, "rt")) {
                if (!strcmp(eq + 1, "h0right")) p->hat_rt = 1;
                else if (atoi(eq + 1) > 0) p->btn_rt = atoi(eq + 1);
            }
            /* ★ R557 E2：模拟扳机轴（l2_ax=+2 / r2_ax=-5）。426 条里 95 条 L2/R2 只有
             *   模拟轴（无 l2/r2 按键序号）⇒ 旧解析器直接丢 L2/R2。dense 轴号见上注释。 */
            /* ★ R559（±0 陷阱根治）：官方语言 `lf_ax=-0`/`rt_ax=+0`（116 条）里 0 是
             *   **轴号**、符号是方向；atoi("-0")==0 会把"X 轴负半轴"读成"无轴"，
             *   负半轴 (value<center) 永不命中 ⇒ 左方向死键。编码 sign*(N+1)：
             *   -0→-1、+0→+1、-1→-2、+1→+2 …；0 保留"无轴"。 */
            else if (!strcmp(tok, "l2_ax")) p->ax_l2 = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "r2_ax")) p->ax_r2 = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "up_ax")) p->ax_up = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "dn_ax")) p->ax_dn = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "lf_ax")) p->ax_lf = cgm_ax_enc(eq + 1);
            else if (!strcmp(tok, "rt_ax")) p->ax_rt = cgm_ax_enc(eq + 1);
            else if ((s = key_slot(tok)) >= 0) p->btn[s] = atoi(eq + 1);
        }
        n++;
    }
    fclose(f);
    g_prof_n = n;
    RARCH_LOG("[evdev] db 载入 %d 条 profile <- %s\n", n, p);
    CGM_EV_TRACE(CGM_EV_DBCOUNT, (unsigned)n);
    return n;
}

/* ---------------- 设备探测 / 匹配 ---------------- */

static int has_bit(const unsigned long *bits, int b)
{
    return (int)((bits[b / (int)LONG_BITS] >> (b % (int)LONG_BITS)) & 1UL);
}

/* 枚举该设备按键的**序号→keycode** —— 必须逐字对齐 RetroArch udev_joypad.c
 * （官方 udev_add_pad，见 libretro/RetroArch input/drivers_joypad/udev_joypad.c）。
 *
 * ★★★ R517 根修（41 轮「L/R 无反应 + 其它按键异常」根因）：
 *   官方是**四段式**枚举，顺序决定 `controller_db.txt` 里 `input_*_btn = "N"`
 *   那个 N 到底指向哪个 keycode：
 *
 *     for (i = KEY_UP;   i <= KEY_DOWN;              i++) if (test_bit) bind[i] = buttons++;
 *     for (i = BTN_MISC; i <  KEY_MAX;               i++) if (test_bit) bind[i] = buttons++;
 *     for (i = 0;        i <  KEY_UP;                i++) if (test_bit) bind[i] = buttons++;
 *     for (i = KEY_DOWN+1;i <  BTN_MISC;             i++) if (test_bit) bind[i] = buttons++;
 *
 *   旧实现只做了第 ② 段（BTN_MISC..KEY_MAX），漏掉 ①③④。
 *   ⇒ 只要设备在 KEY_* 区间（键盘式按键、部分国产手柄/摇杆会报 KEY_* ）有任何置位，
 *     后续所有序号整体偏移 ⇒ `l`/`r` 指向错误 keycode ⇒ L/R 无反应、其它键错位。
 *
 *   附：RetroArch 官方 `UDEV_NUM_BUTTONS = 64`，与本文件 g_btn_code[4][64] 一致。
 * 【回退】删掉 ①③④ 三段，只留 BTN_MISC 段。 */
static void build_btn_order(int slot, const unsigned long *keyb)
{
    int i, k = 0;
    g_btn_n[slot] = 0;
    /* ① KEY_UP..KEY_DOWN（官方第一段） */
    for (i = KEY_UP; i <= KEY_DOWN && k < 64; i++)
        if (has_bit(keyb, i)) g_btn_code[slot][k++] = i;
    /* ② BTN_MISC..KEY_MAX（官方第二段） */
    for (i = BTN_MISC; i < KEY_MAX && k < 64; i++)
        if (has_bit(keyb, i)) g_btn_code[slot][k++] = i;
    /* ③ 0..KEY_UP-1（官方第三段） */
    for (i = 0; i < KEY_UP && k < 64; i++)
        if (has_bit(keyb, i)) g_btn_code[slot][k++] = i;
    /* ④ KEY_DOWN+1..BTN_MISC-1（官方第四段） */
    for (i = KEY_DOWN + 1; i < BTN_MISC && k < 64; i++)
        if (has_bit(keyb, i)) g_btn_code[slot][k++] = i;
    g_btn_n[slot] = k;
}

/* ★ R557（审计 E3）：dense 轴枚举 —— 逐字对齐 RetroArch udev_joypad.c 的 axes_bind：
 *     for (i = 0; i < ABS_MISC && axes < NUM_AXES; i++) {
 *         if (i == ABS_HAT0X) { i = ABS_HAT3Y; continue; }   // 跳过 hat
 *         if (test_bit(i, absbit)) { EVIOCGABS(i); if (max>min) axes_bind[i] = axes++; }
 *     }
 *   语义：只把设备**真实报出且量程合法**的轴（hat 除外）压成稠密序号 0..31；
 *   `controller_db.txt` 里所有 `_ax` 字段的 N 都是这个 dense 序号。
 *   校准（center/flat）在此一并取回 —— R322 的"静止值≠0"防护从 X/Y 泛化到全部 dense 轴。 */
static void build_axis_order(int slot, int fd, const unsigned long *absb)
{
    int i, k = 0;
    g_ax_n[slot] = 0;
    for (i = 0; i < 4; i++) g_ax_code[slot][i] = -1;   /* 先清前 4 个（dpad 常用区） */
    for (i = 0; i < (int)sizeof g_ax_dense[slot]; i++) g_ax_dense[slot][i] = 255u;
    for (i = 0; i < ABS_MISC && k < CGM_AX_N; i++) {
        struct input_absinfo ai;
        if (i == ABS_HAT0X) { i = ABS_HAT3Y; continue; }   /* 官方同款跳过 */
        if (!has_bit(absb, i)) continue;
        if (ioctl(fd, EVIOCGABS(i), &ai) < 0) continue;
        if (ai.maximum <= ai.minimum) continue;
        g_ax_code[slot][k] = i;
        if (i < (int)sizeof g_ax_dense[slot]) g_ax_dense[slot][i] = (unsigned char)k;
        /* 校准：center=(min+max)/2；flat=max(内核 flat, 量程/32)——同 R322 */
        g_axis_cal[slot][k][0] = (ai.minimum + ai.maximum) / 2;
        {
            int rng_flat = (ai.maximum - ai.minimum) / 32;
            g_axis_cal[slot][k][1] = ai.flat > rng_flat ? ai.flat : rng_flat;
        }
        k++;
    }
    g_ax_n[slot] = k;
}

/* raw ABS code → dense 序号；-1 = 不是本 slot 报出的轴（或 ≥64 的轴） */
static int axis_dense(int slot, unsigned short code)
{
    if (code >= sizeof g_ax_dense[slot]) return -1;
    return (g_ax_dense[slot][code] == 255u) ? -1 : (int)g_ax_dense[slot][code];
}

/* dense 序号 → ABS code（供端到端装置反查）；-1 = 无 */
int cgm_evdev_axis_code(int slot, int dense)
{
    if (slot < 0 || slot > 3 || dense < 0 || dense >= CGM_AX_N) return -1;
    return g_ax_code[slot][dense];
}

static int is_gamepad(const unsigned long *keyb, const unsigned long *absb)
{
    /* ★ R569（51 号真机「手柄按键不稳」根因 A，根治）：
     *   对齐内核 joydev 六类手柄判据（drivers/input/joydev.c joydev_ids，
     *   官方原文已核对）：判定依据是设备**能力位图**，六类任一命中即手柄：
     *     {EV_KEY, BTN_JOYSTICK(0x120)}  {EV_KEY, BTN_GAMEPAD(0x130)}
     *     {EV_KEY, BTN_TRIGGER_HAPPY(0x2c0)}  {EV_ABS, ABS_X}
     *     {EV_ABS, ABS_WHEEL(0x08)}  {EV_ABS, ABS_THROTTLE(0x06)}
     *   旧判据两处都错：
     *     ① `has_bit(BTN_SOUTH) || has_bit(BTN_GAMEPAD)` —— BTN_SOUTH==BTN_GAMEPAD==0x130
     *        （input-event-codes.h 铁证：BTN_SOUTH 是 BTN_GAMEPAD 的别名），同一 bit 测两次；
     *     ② `ABS_X && BTN_TRIGGER` —— BTN_TRIGGER==BTN_JOYSTICK==0x120，把「有 ABS_X 的
     *        摇杆但无 0x120 键」与「报 BTN_DPAD(0x220) / BTN_TRIGGER_HAPPY(0x2c0) 的手柄」
     *        整体漏判 ⇒ 这类手柄**根本不被打开**（51 号 slot0 读到事件但无映射的同源问题）。
     *   注：与 RetroArch 官方 `udev_open_joystick`（只要求 test_bit(EV_KEY, evbit)）相比，
     *   本判据仍偏保守——但设备无 libudev（真机 device_rootfs 无 libudev.so），
     *   必须自判能力位，取内核 joydev 六类是「不漏判手柄」与「不错判键盘/鼠标」的平衡点。 */
    if (has_bit(keyb, BTN_JOYSTICK)) return 1;      /* 0x120 老式摇杆 / trigger */
    if (has_bit(keyb, BTN_GAMEPAD)) return 1;       /* 0x130 游戏手柄（BTN_SOUTH 同值） */
    if (has_bit(keyb, BTN_TRIGGER_HAPPY)) return 1; /* 0x2c0 多键手柄 */
    if (has_bit(absb, ABS_X)) return 1;             /* 有绝对轴：摇杆 */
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

/* profile 匹配 —— **逐字对齐 RetroArch `input_autoconfigure_tuple_affinity`** 得分语义
 *   （tasks/task_autodetect.c，官方原文已存 build/_ra/ta.c）：
 *     vid+pid 精确命中 → affinity += 30；
 *     设备名 string_is_equal（!strcmp 精确相等，大小写敏感）→ affinity += 20；
 *     阈值 20；取**最高 affinity**，并列时取表序第一条（官方 winner 循环是
 *     `if (a > best_affinity)` 严格大于 ⇒ 同分保留先出现者）。
 *
 * ★★★ R570（52 号「按键错位」根因，根治）：
 *   旧实现的 ⑤ 分支「同一 vid:pid 有多条候选且名字都不精确相等 ⇒ 返回 NULL ⇒ 兜底映射」
 *   **违背官方语义**。官方里 vid:pid 命中本身就是 **30 分 ≥ 20 阈值**，即使名字对不上
 *   也必然命中（名字只是把同 vid:pid 的多条候选再 +20 排序消歧）。
 *   旧逻辑的后果（真机铁证）：20bc:5500（BETOP AX1 BFM + ShanWan PS3/PC 两条）、
 *   0079:0006（DragonRise/Microntek/SWITCH/Retrolink 等多条）这类国产柄识别出的
 *   vid:pid 都命中多条、设备名常对不上任何一条 ⇒ 整个 profile 被弃 ⇒ 落兜底映射
 *   ⇒ face button 用非标准 keycode ⇒ A(0x2000)/B(0x4000) 全丢、方向键错位。
 *   根治：完整按官方算分，只叠加 (vid,pid) 双命中=50、唯一=30、name-exact=20 的排序，
 *   再在**全表无一达到 20 分**时才做 name-only 子串回退（product 有意偏离，最弱）。
 *   注意：phys ±10 那项官方才有、实现无 phys 数据 ⇒ 忽略（官方对该项也是可选）。 */
static const cgm_prof *match_prof(unsigned short vid, unsigned short pid, const char *name)
{
    int i, best = -1, best_score = 0;
    int has_name = (name && name[0]);

    for (i = 0; i < g_prof_n; i++) {
        const cgm_prof *p = &g_prof[i];
        int score = 0;
        /* vid+pid 精确命中（官方 +30） */
        if (vid && pid && p->vid == vid && p->pid == pid)
            score += 30;
        /* 设备名精确相等（官方 +20） */
        if (has_name && p->name[0] && !strcmp(name, p->name))
            score += 20;
        if (score > best_score) {          /* 严格大于 ⇒ 同分保留表序第一条 */
            best_score = score;
            best = i;
        }
    }
    if (best >= 0 && best_score >= 20)
        return &g_prof[best];

    /* name-only 子串回退（product 有意偏离，仅全表无 20 分时；R517 实测必要性） */
    if (has_name)
        for (i = 0; i < g_prof_n; i++)
            if (g_prof[i].name[0] && strstr(name, g_prof[i].name))
                return &g_prof[i];
    return NULL;
}

/* ★ R550b：/dev/input 是否自上次扫描后发生过变化（设备增删）。
 *   旧判据用目录 st_mtime/st_ctime（秒级精度）：真机/QEMU 在同秒内新建第二个设备
 *   时 mtime/ctime 不变 ⇒ changed=0 ⇒ slot 永不重扫（h3 dual S2/S4 0/10 实测）。
 *   新判据：用节点名集合做廉价指纹——只做 readdir 取名（无 open/ioctl），
 *   节点增删必改变集合。代价远小于全量枚举（无逐设备 ioctl），且不受秒级精度限制。
 *   返回：1 = 有变化（或首次）⇒ 应立即重扫；0 = 无变化。 */
/* ★ R551：把 /dev/input 里的 eventN 名字收集起来并按**数字升序**排序。
 *   为什么要排序：
 *     · readdir 顺序 = devtmpfs 哈希序（46 号实测 event3,event2,event1,event0），
 *       不稳定也不等于内核注册序；原厂 jsN 是内核按注册序分配 minor（js0=第一个注册）。
 *     · 若按 readdir 序分配 slot，slot0 可能不是"第一个注册的设备" ⇒ 菜单只读 P1(slot0)
 *       时出现"1拖1 有反应、1拖2 没反应"（46 号 slot0 0 事件 / slot1,2 有事件）。
 *     · 指纹也必须顺序无关（排序后再算），否则 readdir 顺序抖动会被误判为"设备变化"
 *       ⇒ 触发重扫 ⇒ 槽位重排（"按几下就没反应"的来源之一）。
 *   返回：节点数（<0 = 打不开目录），names 写入 out（每项 16 字节，最多 maxn 项）。 */
static int input_list_events(char names[][16], int maxn)
{
    DIR *d = opendir("/dev/input");
    struct dirent *e;
    int n = 0, i, j;
    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL && n < maxn) {
        const char *s = e->d_name;
        if (strncmp(s, "event", 5) != 0) continue;
        if (s[5] < '0' || s[5] > '9') continue;
        snprintf(names[n], 16, "%s", s);
        n++;
    }
    closedir(d);
    /* 插入排序：按 event 后的数字升序（原厂 jsN 注册序的近似：minor 递增分配） */
    for (i = 1; i < n; i++) {
        char tmp[16];
        int key = atoi(names[i] + 5);
        snprintf(tmp, sizeof tmp, "%s", names[i]);
        j = i - 1;
        while (j >= 0 && atoi(names[j] + 5) > key) {
            snprintf(names[j + 1], 16, "%s", names[j]);
            j--;
        }
        snprintf(names[j + 1], 16, "%s", tmp);
    }
    return n;
}

/* ★ R568（根治）：inotify 事件驱动热插拔 —— 取代每帧 opendir/readdir 全量扫描。
 *
 *   旧实现（R550b）：每个空闲 slot 每帧（15ms）调一次 input_dir_fp()
 *   ⇒ 每帧最多 4 次 opendir+readdir+closedir（真机 48 号 trace：opendir 1121 次 /
 *   readdir 12278 次 / closedir 1115 次，5 秒内），叠加 DIAG 对每次 readdir/open/ioctl
 *   落日志 ⇒ SD 卡写放大 + CPU 饥饿 ⇒ 写风暴 / trace.log 损坏 / 开机卡死重启。
 *
 *   根治：watch /dev/input 目录本身（内核 devtmpfs 创建/删除 eventN 节点时由
 *   vfs_mknod/vfs_unlink → fsnotify 自动投递 IN_CREATE/IN_DELETE；设备拔出时 evdev
 *   还会让已打开的 fd 在 read() 返回 -ENODEV，见内核 drivers/input/evdev.c evdev_read）。
 *   每帧只做**一次**非阻塞 read(inotify_fd)（无事件即 EAGAIN，零扫描、零日志风暴），
 *   有事件才递增 g_hotplug_epoch ⇒ 各 slot 按 epoch 比对后各做一次真实枚举。
 *
 *   依据（已联网核对原文）：
 *     · kernel inotify(7)：inotify_init1(IN_NONBLOCK|IN_CLOEXEC)、
 *       inotify_add_watch(dir, IN_CREATE|IN_DELETE|IN_MOVED_FROM|IN_MOVED_TO|IN_ATTRIB)
 *     · kernel v4.4 drivers/base/devtmpfs.c handle_create() → vfs_mknod()、
 *       handle_remove() → vfs_unlink()（均为正常 VFS 操作，触发目录 fsnotify 事件）
 *     · kernel v4.4 drivers/input/evdev.c evdev_read()：!evdev->exist ⇒ return -ENODEV
 *     · Android EventHub.cpp 同款 inotify_init + add_watch(DEVICE_PATH, IN_DELETE|IN_CREATE)
 *   设备 glibc 2.29 / 内核 4.4.143 均支持 inotify（自 2.6.13）。
 *
 *   退化路径：若 inotify 初始化失败（理论不可达），input_dir_changed 返回 1 ⇒
 *   退回旧的逐帧枚举行为（功能不丢，只丢"免扫描"优化）。 */
static void hotplug_ensure(void)
{
    if (g_inotify_fd < 0) {
        /* 只用 inotify_init1(IN_NONBLOCK|IN_CLOEXEC)：设备 glibc 2.29 / 内核 4.4 自 2.6.13
         * 即支持；失败（如内核裁掉 CONFIG_INOTIFY_USER）⇒ fd 保持 -1，input_dir_changed
         * 返回 1 退回旧的逐帧枚举（功能不丢，只丢"免扫描"优化），不引入 fcntl 额外依赖。 */
        g_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (g_inotify_fd < 0) {
            static int logged;
            if (!logged) { logged = 1; RARCH_LOG("[evdev] inotify 初始化失败 errno=%d（退回逐帧枚举）\n", errno); }
            return;
        }
    }
    if (g_inotify_wd < 0) {
        /* /dev/input 可能在启动早期尚未挂载/创建 ⇒ 每次调用轻量重试一次 add_watch，
         * 一旦成功就不再进来（g_inotify_wd >= 0）。IN_IGNORED 后也会回到这里重挂。 */
        g_inotify_wd = inotify_add_watch(g_inotify_fd, "/dev/input",
                                         IN_CREATE | IN_DELETE | IN_ATTRIB
                                         | IN_MOVED_FROM | IN_MOVED_TO);
    }
}

/* 每帧最多调用一次（非阻塞）：排空 inotify 队列；有事件 ⇒ g_hotplug_epoch++。
 * 无事件时仅一次 read()（EAGAIN）返回。 */
static void hotplug_drain(void)
{
    char buf[4096] __attribute__((aligned(8)));
    ssize_t n;
    if (g_inotify_fd < 0) return;
    for (;;) {
        n = read(g_inotify_fd, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;                               /* EAGAIN（无事件）或真实错误：本轮结束 */
        }
        {
            /* 检查控制事件：IN_IGNORED（watch 被内核移除，如 /dev/input 被重建/卸载）
             * ⇒ 置 wd=-1，下次 hotplug_ensure 自动重挂。IN_Q_OVERFLOW 无需特殊处理：
             * 本次 read 已让 epoch++ ⇒ 各 slot 会做一次完整重枚举。 */
            ssize_t off = 0;
            while (off + (ssize_t)sizeof(struct inotify_event) <= n) {
                const struct inotify_event *ie =
                    (const struct inotify_event *)(buf + off);
                if (ie->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT))
                    g_inotify_wd = -1;
                off += (ssize_t)sizeof(struct inotify_event) + (ssize_t)ie->len;
            }
        }
        g_hotplug_epoch++;
        CGM_EV_TRACE(CGM_EV_HOTPLUG_EPOCH, g_hotplug_epoch);
    }
}

static int input_dir_changed(int slot)
{
    hotplug_ensure();
    if (slot == 0) hotplug_drain();              /* ReadJoystickProc 固定按 0..3 顺序调，slot0 即每帧一次 */
    if (g_inotify_fd < 0) return 1;              /* 无 inotify ⇒ 退回逐帧枚举（旧行为，不丢功能） */
    if (g_inotify_wd < 0) return 1;              /* /dev/input 尚不可 watch ⇒ 继续探测 */
    if (!g_dir_seen[slot]) return 1;             /* 首帧：必须采样一次 */
    if (g_hotplug_epoch != g_slot_epoch[slot]) return 1;   /* 硬件增删事件 ⇒ 重扫 */
    return 0;
}

/* 扫描完成后记下"已消费到 hotplug_epoch"，供下次比对（不再做 readdir 指纹） */
static void input_dir_capture(int slot)
{
    if (g_hotplug_epoch == 0) g_hotplug_epoch = 1;     /* 确保首帧基线非 0 */
    g_slot_epoch[slot] = g_hotplug_epoch;
    g_dir_seen[slot] = 1;
    g_skip_logged[slot] = 0;
}

int cgm_evdev_open(int slot)
{
    if (slot < 0 || slot > 3) return -1;
    if (g_fd[slot] >= 0) return g_fd[slot];
    /* ★ R324：失败退避——「上次枚举未找到手柄」后 1s 内不再重枚举。
     *   否则 ReadJoystickThread 每 ~15ms 调 ReadUSBJoy(0..3)，无手柄时每槽都全量
     *   opendir(/dev/input)+open(event0)+ioctl×4+close，真机 18 轮实测 42 次空转，
     *   拖垮 UI 主循环 ⇒ menu.raw 图块表从未加载 ⇒「满屏只加载几块+宕机」。 */
    /* ★★★ R543：退避改为**扫描级**（一个全局值），且 /dev/input 有变化时**立即**重扫。
     *   R324 的按-slot 退避会把"新插入的设备"堵在冷期外（见上方状态区注释）。 */
    {
        /* ★ R550：删除时间退避（44 号真机铁证：slot3 空闲时每秒全量重扫 3 台已占用设备，
         *   单轮 148–216 jiffies，扫描窗内事件消费停滞 ⇒ 按键迟滞数百毫秒）。
         *   /dev/input 的 mtime/ctime 只在设备节点增删时变：未变时**根本不进扫描循环**。 */
        int changed = input_dir_changed(slot);
        if (!changed) {
            /* ★ R568：只在"刚扫描过→首次跳过"时打一条；每帧都打 = 4 条/帧 ≈ 268 行/秒
             *   的 DIAG 写入（48 号 trace 的 E a=0x02 共 1114 条），是写风暴的一部分。 */
            if (!g_skip_logged[slot]) { g_skip_logged[slot] = 1; CGM_EV_TRACE(CGM_EV_SKIP_BACKOFF, slot); }
            return g_fd[slot];   /* 无变化 ⇒ 不扫（无空转、无迟滞窗） */
        }
        g_skip_logged[slot] = 0;
        CGM_EV_TRACE(CGM_EV_RESCAN, slot);
    }
    /* ★★★ R272（回退到第 6 轮形态）：这里曾有"失败退避 1 s"的早退。
     *   第 6 轮（无退避、无去重）实测：tag=K=549、用户证实"按键无迟滞"；
     *   第 7/9 轮（有退避+去重）实测：tag=K=0。用户明确要求"在第 6 轮基础上只修间歇重启"，
     *   因此把这段改动整体撤回，恢复第 6 轮行为。
     *   ★ R324 修订（2026-11-05）：R272 的撤回把「成功后的热插拔去重」与「失败后的退避」
     *     一并移除，导致无手柄时 evdev 全量重枚举空转。本版**只恢复失败退避**，
     *     成功路径与去重仍保持 R272 撤回后的形态（不改第 6 轮按键语义）。 */
    /* ★ R257：懒加载 controller_db.txt（幂等）。此前 load_db 只在 cgm_evdev_init 里被调，
     *   而主链 ReadUSBJoy 只调 cgm_evdev_poll→cgm_evdev_open，从不调 cgm_evdev_init
     *   ⇒ 426 条 profile 从未装载，match_prof 恒返回 NULL，只剩兜底映射（全量库形同虚设）。 */
    load_db(db_path_resolve());
    g_scan_gen++;
    CGM_EV_TRACE(CGM_EV_SCAN, (unsigned)(slot | (g_scan_gen << 8)));
    /* 采样节点集合指纹：本次扫描后的基线（扫描期间的增删下次调用即被检测） */
    input_dir_capture(slot);
    /* ★ R551：按 eventN 数字升序枚举（对齐原厂 jsN 注册序），不再依赖 readdir 哈希序 */
    {
    char evnames[16][16];
    int nev = input_list_events(evnames, 16);
    int evi;
    if (nev < 0) {
        RARCH_LOG("[evdev] /dev/input 打不开（errno=%d）\n", errno);
        return -1;
    }
    for (evi = 0; evi < nev; evi++) {
        const char *evname = evnames[evi];
        char path[128], name[256];
        unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
        unsigned long absb[BITS_TO_LONGS(ABS_MAX + 1)];
        struct input_id id;
        int fd, got = 0;
        const cgm_prof *pr;
        snprintf(path, sizeof path, "/dev/input/%s", evname);
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        memset(keyb, 0, sizeof keyb);
        memset(absb, 0, sizeof absb);
        memset(name, 0, sizeof name);
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb) < 0) got = -1;
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absb), absb) < 0) got = -1;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) got = -1;
        memset(&id, 0, sizeof id);
        if (ioctl(fd, EVIOCGID, &id) < 0) got = -1;
        if (got < 0 || !is_gamepad(keyb, absb)) { close(fd); continue; }
        /* ★★★ R518 根修「一个手柄控制两个角色」（42 轮实测）：
         *   设备归属去重 —— 以 `st_rdev`（设备 inode）为准，**同一条物理设备只分给最低号 slot**。
         *
         *   为什么 R272 当初撤掉去重、而 R518 要加回来（两次判据不同，别混为一谈）：
         *     · R272 撤的是「按打开顺序抢占」的旧实现 —— 它让 slot1..3 完全打不开，
         *       只能退回 origin jsdev 路径，那是真缺陷。
         *     · R518 用的是**设备身份**判据：先算出"这台设备应归属哪个 slot"，
         *       只有 slot == 归属 slot 时才打开；其余 slot 直接跳过**这台设备**，
         *       继续枚举**别的** event*，仍能打开第二/第三条手柄。
         *   ⇒ 一条手柄 = 一个 port；两条手柄 = 两个 port。不会出现"一柄控两角色"
         *     （旧行为：4 个 slot 各自打开同一设备，ReadJoystickProc 把 slot0 与 slot1
         *      的值分别写进 P1/P2 位域 ⇒ 游戏里两个角色同时动，42 轮用户实测）。
         *   拔出后 st_rdev 消失 ⇒ 归属自然释放，新设备可重新占位（配合 revalidate）。 */
        {
            struct stat st_dev_now;
            int owner;
            if (fstat(fd, &st_dev_now) < 0) { close(fd); continue; }
            /* ★ R543：判据改为「**任一** slot 持有 ⇒ 本 slot 跳过」。
             *   旧判据只查 j < slot：当 slot0 的设备被拔、slot0 重新枚举时，
             *   会把 slot1 正在用的设备再开一遍 ⇒ 一柄控两角色（真机「2 号手柄串键」同源）。
             *   一条物理设备在任一时刻只归一个 slot，与 slot 编号大小无关。 */
            owner = slot;
            {
                int j;
                for (j = 0; j < 4; j++) {
                    if (j == slot) continue;
                    if (g_owner_rdev[j] == (unsigned long long)st_dev_now.st_rdev
                        && g_fd[j] >= 0) {
                        owner = j;   /* 已被别的 slot 持有 */
                        break;
                    }
                }
            }
            if (owner != slot) {
                CGM_EV_TRACE(CGM_EV_OWNED, (unsigned)((owner << 8) | (unsigned)atoi(evname + 5)));
                close(fd);
                continue;    /* 这台设备归别人，继续枚举下一条 event* */
            }
            g_owner_rdev[slot] = (unsigned long long)st_dev_now.st_rdev;
        }
        pr = match_prof(id.vendor, id.product, name);
        g_match[slot] = pr;
        build_btn_order(slot, keyb);
        /* ★ R557：dense 轴枚举 + 校准（取代旧"只认 ABS_X/ABS_Y"的硬编码）*/
        build_axis_order(slot, fd, absb);
        g_fd[slot] = fd;
        g_key[slot] = 0;
        /* R527：记录真实路径（观测用） */
        { size_t L = strlen(path); if (L >= sizeof g_devpath[slot]) L = sizeof g_devpath[slot] - 1;
          memcpy(g_devpath[slot], path, L); g_devpath[slot][L] = 0; }
        RARCH_LOG("[evdev] slot%d 打开 %s  name='%s' vid:pid=%04x:%04x ver=%04x btn_n=%d first_key=0x%03x profile=%s\n",
               slot, path, name, id.vendor, id.product, (unsigned)id.version,
               g_btn_n[slot], g_btn_n[slot] > 0 ? (unsigned)g_btn_code[slot][0] : 0,
               pr ? pr->name : "(兜底映射)");
        CGM_EV_TRACE(CGM_EV_OPENED, (unsigned)((slot << 16) | (unsigned)(atoi(evname + 5) << 8)
                                               | (unsigned)g_btn_n[slot]));
        CGM_EV_TRACE(CGM_EV_VER, (unsigned)id.version);
        /* ★ R570：vid:pid + profile 下标真机可见（val 高位 vid、低位 pid；
         *   profile 下标 0..n-1，兜底失败 = 0xffff）。 */
        CGM_EV_TRACE(CGM_EV_VIDPID, (unsigned)(((unsigned)id.vendor << 16) | (unsigned)id.product));
        CGM_EV_TRACE(CGM_EV_PROFILE, pr ? (unsigned)(pr - g_prof) : 0xffffu);
        return fd;
    }
    }
    CGM_EV_TRACE(CGM_EV_NOFREE, slot);
    return -1;   /* ★ R272：不再设退避时间戳（随去重一并撤回）—— R324 恢复失败退避 */
}

int cgm_evdev_db_count(void) { return g_prof_n; }

/* ★ R257：供 ReadUSBJoy 判定"evdev 是否就绪"。
 *   真机有 /dev/input/event* ⇒ ready=1 走全量库；qemu/精简内核无 event* ⇒ ready=0
 *   ⇒ 上层回退 joydev 原逻辑，绝不失灵。内部会懒加载 db + 尝试打开（幂等）。 */
int cgm_evdev_ready(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    if (g_fd[slot] < 0) (void)cgm_evdev_open(slot);
    return g_fd[slot] >= 0;
}

const char *cgm_evdev_profile_name(int slot)
{
    if (slot < 0 || slot > 3) return NULL;
    return g_match[slot] ? g_match[slot]->name : NULL;
}

/* ★ R521：纯状态读取（无 IO）。端到端测试注入真实事件后靠它断言位域，
 *   不能靠 poll 的返回值——poll 无事件时返回同一值，无法区分
 *   "没读到事件" 与 "读到了但状态未变"。 */
unsigned int cgm_evdev_state(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    return g_key[slot];
}

/* ★ R527：该 slot 实际打开的 device node（"/dev/input/eventN"），未打开返回 ""。
 *   纯观测接口：让端到端测试能自证"产品打开的是不是我造的那台设备"，
 *   而不是靠日志推测（上一轮 30 台全测了键盘，正是因为无法自证）。 */
const char *cgm_evdev_devnode(int slot)
{
    if (slot < 0 || slot > 3) return "";
    return g_devpath[slot];
}

/* ★ R532：该 slot 枚举出的按键个数（`build_btn_order()` 的产物）。
 *   纯观测接口。端到端门禁用"外部规格算出的键数"与它对比，
 *   即可独立判定段①②③④ 顺序是否写错 —— 不依赖任何按键注入。 */
int cgm_evdev_btn_count(int slot)
{
    if (slot < 0 || slot > 3) return 0;
    return g_btn_n[slot];
}

/* ---------------- 事件 → rkgame 位域 ----------------
 * ★ R322 语义定案（16 号 trace 根因）：旧实现在三处把"释放/回中"事件映射成 0
 *   —— 置位后永不清除 ⇒ 方向键永久卡死（tag=K 358/358 恒 0x40；第 6 轮 0xf0
 *   组合同源，被重启病掩盖）。新语义：映射只回答"该事件管哪些位"，置位/清位由
 *   统一出口执行：KEY 按下/连发(≠0)置位、释放(0)清位；hat ±1 置位、回中(0)清两端
 *   （hat 中心值就是 0，pair 技法安全）；摇杆绝对轴 center≠0，**不能**走该出口，
 *   在 ev_apply 内直接维护（见下）。 */

/* 兜底映射：BTN_* → 位（不看 value）；hat0 回中返回"两端并"交统一出口清 */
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
        /* ★ R557 E6：兜底补 BTN_TL2/TR2（兜底映射里 TL1/TR1 已有，TL2/TR2 缺失 ⇒
         *   无 profile 命中时 L2/R2 永远不通）。 */
        case BTN_TL2:   bit = RK_TL2; break;
        case BTN_TR2:   bit = RK_TR2; break;
        case BTN_SELECT:bit = RK_SELECT; break;
        case BTN_START: bit = RK_START; break;
        /* ★ R569（51 号「方向键全丢」根因 B，根治）：
         *   部分手柄（尤其老式/街机摇杆与无 profile 的国产柄）方向键直接上报
         *   BTN_DPAD_UP/DOWN/LEFT/RIGHT(0x220-0x223)，而非 hat0 或 ABS 轴。
         *   旧 map_fallback 只处理 hat0/轴 ⇒ 无 profile 命中时这四个键位直接丢弃
         *   （51 号 trace 铁证：slot0 读到 45 个事件但 P1 位域恒 0，方向键全无响应）。
         *   补齐为方向位，与 hat0 同语义走统一出口置/清位。 */
        case BTN_DPAD_UP:    bit = RK_UP;    break;
        case BTN_DPAD_DOWN:  bit = RK_DOWN;  break;
        case BTN_DPAD_LEFT:  bit = RK_LEFT;  break;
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

static int code_of_index(int slot, int idx)
{
    if (idx < 0 || idx >= g_btn_n[slot]) return -1;
    return g_btn_code[slot][idx];
}

/* 单事件应用：含 profile 按键/ hat / 摇杆绝对轴与兜底映射，唯一维护 g_key[slot]。
 * 独立成函数以便离线单元门禁（tools/test_evdev_state.c）直接注入事件序列。
 * ★ R557：dpad 按键序号（E1）与模拟扳机轴（E2）在此并入；轴判定一律走 dense 序号（E3）。 */
/* dense 轴方向求值：事件落在 axis_spec 指定的轴上时，
 *   返回 1 = 命中（超出死区）、-1 = 该轴事件但未命中（应清位）、0 = 不是这根轴。
 * ★ R559：axis_spec 是 sign*(dense+1) 编码（去掉 ±0 的符号丢失），0=无轴。 */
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
    const cgm_prof *p = g_match[slot];
    unsigned int hit = 0;
    int ax_direct = 0;

    if (p != NULL) {
        int i;
        for (i = 0; i < 12; i++) {
            int code = code_of_index(slot, p->btn[i]);
            if (code < 0) continue;
            if (ev->type == EV_KEY && ev->code == (unsigned short)code) {
                switch (i) {
                case 0: hit = RK_A; break; case 1: hit = RK_B; break;
                case 2: hit = RK_X; break; case 3: hit = RK_Y; break;
                case 4: hit = RK_TL1; break; case 5: hit = RK_TR1; break;
                case 6: hit = RK_TL2; break; case 7: hit = RK_TR2; break;
                case 10: hit = RK_SELECT; break; case 11: hit = RK_START; break;
                default: break;
                }
            }
        }
        /* ★ R557 E1：dpad 作为按键序号（up=11 等）——走与 b/a/l/r 完全相同的
         *   code_of_index 通道，按键松开经统一出口清位。 */
        if (hit == 0 && ev->type == EV_KEY) {
            int dirs[4][2] = { {p->btn_up, (int)RK_UP}, {p->btn_dn, (int)RK_DOWN},
                               {p->btn_lf, (int)RK_LEFT}, {p->btn_rt, (int)RK_RIGHT} };
            for (i = 0; i < 4 && hit == 0; i++) {
                int code = code_of_index(slot, dirs[i][0]);
                if (code >= 0 && ev->code == (unsigned short)code) hit = (unsigned int)dirs[i][1];
            }
        }
        if (hit == 0 && ev->type == EV_ABS) {
            if (p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt) {
                if (ev->code == ABS_HAT0Y)
                    hit = (ev->value < 0) ? RK_UP
                        : ((ev->value > 0) ? RK_DOWN : (RK_UP | RK_DOWN));
                else if (ev->code == ABS_HAT0X)
                    hit = (ev->value < 0) ? RK_LEFT
                        : ((ev->value > 0) ? RK_RIGHT : (RK_LEFT | RK_RIGHT));
            } else {
                /* ★ R557 E2/E3：方向轴 + 模拟扳机轴，统一走 dense 序号 + 校准。
                 *   扳机轴（l2_ax/r2_ax）与方向轴（up_ax 等）用同一套 center/flat
                 *   判据：按压 = (value-center) * 极性 > flat。量程 0..255 的扳机
                 *   center=128、静止在 0 或 255 端即 (0-128)=-128 不命中 ⇒ 天然正确。 */
                int d = axis_dense(slot, ev->code);
                if (d >= 0 && g_axis_cal[slot][d][0] >= 0) {
                    int c = g_axis_cal[slot][d][0];
                    int f = g_axis_cal[slot][d][1];
                    long dv = (long)ev->value - c;
                    unsigned int set = 0, clr = 0;
                    struct { int spec; unsigned int bit; } axes[6] = {
                        { p->ax_up, RK_UP }, { p->ax_dn, RK_DOWN },
                        { p->ax_lf, RK_LEFT }, { p->ax_rt, RK_RIGHT },
                        { p->ax_l2, RK_TL2 }, { p->ax_r2, RK_TR2 },
                    };
                    int has_any = 0, r;
                    for (i = 0; i < 6; i++) if (axes[i].spec) has_any = 1;
                    if (has_any) {
                        for (i = 0; i < 6; i++) {
                            r = ax_eval(axes[i].spec, d, dv, f);
                            if (r > 0) set |= axes[i].bit;
                            else if (r < 0) clr |= axes[i].bit;
                        }
                        g_key[slot] = (g_key[slot] | set) & ~clr;
                        ax_direct = 1;
                    }
                }
            }
        }
    }
    if (!ax_direct) {
        if (hit == 0) hit = map_fallback(ev);
        if (hit != 0) {
            if (ev->value != 0) g_key[slot] |= hit;
            else g_key[slot] &= ~hit;
        }
    }
}

/* ★ R550：SYN_DROPPED 重同步 —— 内核在事件队列溢出（或 EVIOCGKEY 失败（极少））时
 *   插入 EV_SYN/SYN_DROPPED，意味着"自上一个 SYN_REPORT 以来的丢弃区段不可信"。
 *   官方 evdev 语义要求用户态：丢弃当前未完成包 ⇒ EVIOCGKEY/EVIOCGABS 取当前真实状态
 *   重建 g_key。44 号真机症状（按几下后无反应）很可能与本路径缺失 + 单事件消费叠加：
 *   队列溢出后 g_key 状态与真实按键脱同步，而设备 fd 仍健康 ⇒ 之后按键事件被错误叠加。
 *   这里在收到 DROPPED 时：g_key 清零 → EVIOCGKEY(BITS) 逐码重建按键位 → 关键绝对轴
 *   (X/Y/HAT0X/HAT0Y) 取 EVIOCGABS 当前值重新喂 ev_apply。 */
static void ev_resync(int slot)
{
    if (g_fd[slot] < 0) return;
    CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)slot);
    g_key[slot] = 0;
    {
        unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
        memset(keyb, 0, sizeof keyb);
        if (ioctl(g_fd[slot], EVIOCGKEY(sizeof keyb), keyb) == 0) {
            struct input_event e;
            int i;
            memset(&e, 0, sizeof e);
            e.type = EV_KEY;
            for (i = 0; i <= KEY_MAX; i++) {
                if (has_bit(keyb, i)) {
                    e.code = (unsigned short)i;
                    e.value = 1;
                    ev_apply(slot, &e);
                }
            }
        }
    }
    {
        static const int axes[4] = { ABS_X, ABS_Y, ABS_HAT0X, ABS_HAT0Y };
        int a;
        for (a = 0; a < 4; a++) {
            struct input_absinfo ai;
            if (ioctl(g_fd[slot], EVIOCGABS(axes[a]), &ai) == 0) {
                struct input_event e;
                memset(&e, 0, sizeof e);
                e.type = EV_ABS;
                e.code = (unsigned short)axes[a];
                e.value = ai.value;
                ev_apply(slot, &e);
            }
        }
    }
}

unsigned int cgm_evdev_poll(int slot)
{
    struct input_event ev;
    ssize_t n;
    if (slot < 0 || slot > 3) return 0;
    /* ★ R568：slot0 每帧排空一次 inotify（即使 slot0 已打开设备也走这里）——
     * ReadJoystickProc 固定按 slot0..3 顺序调用，保证每帧恰好一次非阻塞 read。 */
    if (slot == 0) { hotplug_ensure(); hotplug_drain(); }
    if (g_fd[slot] < 0) { (void)cgm_evdev_open(slot); return (int)g_key[slot]; }
    /* ★★★ R518 根修「换手柄后黑屏且无效 / 插回原手柄也失效」（42 轮实测）：
     *   旧实现在 g_fd[slot] >= 0 时**永远不重新枚举**，只有 read 返回 ENODEV/EIO 才 close。
     *   但内核在设备被拔出时可能：
     *     ① 让 read 一直返回 0 或 EAGAIN（不是 ENODEV）⇒ fd 永远"看起来还活着"；
     *     ② 旧 fd 变成悬挂引用，read 成功但拿到的是垃圾/空事件；
     *   ⇒ slot0 死占住，新手柄插上后永远分不到（归属表里 0 号槽还被旧 rdev 占着）。
     *   新做法：每帧读之前先 fstat(fd) 校验设备是否仍存在（廉价：一次 fstat）；
     *   若 st_rdev 与归属表不符或 fstat 失败 ⇒ 关闭 + 清归属 ⇒ 下一帧走 cgm_evdev_open
     *   重新枚举全部 event*，从而接住新手柄。 */
    {
        struct stat st_now;
        if (fstat(g_fd[slot], &st_now) < 0
            || (unsigned long long)st_now.st_rdev != g_owner_rdev[slot]) {
            RARCH_LOG("[evdev] slot%d 设备已移除（fstat 校验失败）⇒ 关闭并重枚举\n", slot);
            CGM_EV_TRACE(CGM_EV_REMOVED, (unsigned)(slot | 0x100));
            close(g_fd[slot]);
            g_fd[slot] = -1;
            g_owner_rdev[slot] = 0;
            g_match[slot] = NULL;
            g_key[slot] = 0;
            g_devpath[slot][0] = 0;
            (void)cgm_evdev_open(slot);      /* 立刻尝试接住新设备（热插拔） */
            return (int)g_key[slot];
        }
    }
    /* ★ R550：批次排空（官方 evdev 语义）。
     *   内核每 SYN_REPORT 封一个包；本函数一次 poll 把**全部已完整到达的包**消费完：
     *     read 最大 32 事件/批；循环直至 EAGAIN（非阻塞）。
     *   旧实现一次只读 1 个事件 ⇒ 按下+释放（2 事件+1 SYN）在 15ms 轮询下要 3 帧，
     *   且队列在真机 3 台并发下溢出 → SYN_DROPPED → 之后状态错乱（44 号"按几下后无反应"）。
     *   SYN_DROPPED 时：丢弃直至下一 SYN_REPORT 的残片，并 ev_resync() 重建状态。 */
    {
        struct input_event batch[32];
        int dropped = 0;
        int total = 0;
        int ndrop = 0;      /* ★ R560：本 poll 看到的 SYN_DROPPED 次数 */
        for (;;) {
            ssize_t n = read(g_fd[slot], batch, sizeof batch);
            if (n < 0) {
                if (errno == ENODEV || errno == EIO) {
                    RARCH_LOG("[evdev] slot%d read 报 ENODEV/EIO ⇒ 关闭并重枚举\n", slot);
                    CGM_EV_TRACE(CGM_EV_REMOVED, (unsigned)(slot | 0x200));
                    close(g_fd[slot]);
                    g_fd[slot] = -1;
                    g_owner_rdev[slot] = 0;
                    g_match[slot] = NULL;
                    g_key[slot] = 0;
                    g_devpath[slot][0] = 0;
                }
                break;
            }
            if (n == 0) break;
            if (n % (ssize_t)sizeof(struct input_event) != 0) break; /* 理论不可达，防御 */
            {
                int i, cnt = (int)(n / (ssize_t)sizeof(struct input_event));
                for (i = 0; i < cnt; i++) {
                    const struct input_event *e = &batch[i];
                    if (e->type == EV_SYN && e->code == SYN_DROPPED) {
                        dropped = 1;
                        ndrop++;
                        total++;
                        continue;
                    }
                    if (dropped) {
                        total++;
                        if (e->type == EV_SYN && e->code == SYN_REPORT) dropped = 0;
                        continue;   /* 丢弃不可信区段直到下一完整包 */
                    }
                    total++;
                    ev_apply(slot, e);
                }
            }
        }
        /* ★ R560（P1-4 观测缺口根治）：旧代码只在"批次末仍处丢弃态"才 ev_resync+打点
         *   ⇒ 内核确实发了 SYN_DROPPED 且丢弃区段在本批内闭合时，探针一行不发
         *   （_r560b 实测 DROPPED=0 而 DRAINED=382 假象）。现在：只要本 poll
         *   见过 SYN_DROPPED 就打点（b = slot<<8 | 次数），丢弃区段闭合与否
         *   不影响观测；resync 时机不变（EVIOCGKEY 读的是内核当前态，时机等价）。 */
        if (dropped) ev_resync(slot);
        if (ndrop > 0)
            CGM_EV_TRACE(CGM_EV_DROPPED, (unsigned)((slot << 8) | (unsigned)(ndrop & 0xff)));
        if (total > 0)
            CGM_EV_TRACE(CGM_EV_DRAINED, (unsigned)((slot << 8) | (unsigned)(total & 0xff)));
    }
    return (int)g_key[slot];
}
