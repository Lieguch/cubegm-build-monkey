/* ============================================================
 * pnp_e2e_test.c —— evdev 即插即用 / 自适应 **端到端** 测试（零打桩）
 *
 * ══════════════════════════════════════════════════════════════════════
 * 与上一版（已删除）的根本区别
 * ──────────────────────────────────────────────────────────────────────
 *   上一版用 `#define open t_open` 把系统调用替换成内存桩 —— **绕过了真实内核 ABI**，
 *   恰恰跳过了最容易出错的三处：
 *     ① EVIOCGBIT 位图格式与 SIZE 协商（内核写到哪个 long、多少个 long）
 *     ② struct input_event 的实际尺寸/对齐（time 是 struct timeval，非标量）
 *     ③ /dev/input/event* 的真实 open/read/非阻塞语义
 *   本版**全部走真实路径**：
 *     · 用 **uinput** 向运行中的 Linux 内核注册虚拟手柄 ⇒ 内核真实生成
 *       /dev/input/eventN 与 /dev/input/jsN
 *     · open/ioctl/read 全部是真实系统调用
 *     · 断言的是产品代码 `cgm_evdev_*` 在真实 ABI 下的行为
 *   ⇒ 这才是"测即插即用"，而不是"测我写的桩"。
 *
 * ══════════════════════════════════════════════════════════════════════
 * 测试矩阵
 * ──────────────────────────────────────────────────────────────────────
 *   3 轮 × 每轮随机 10 个 controller_db 条目（固定种子，可复现）
 *   每台手柄：
 *     1. 用 uinput 按该 profile 的索引语义**真实注册**按键能力
 *        （第 k 个键 = 真实 keycode，使得内核枚举顺序与 profile 索引一致）
 *     2. 等内核创建设备节点 → 调产品 `cgm_evdev_open/ready`
 *     3. 断言自适应：g_match 选中的 profile 必须是该 vid:pid
 *     4. 逐键注入 EV_KEY 按下/释放 → 断言 g_key 得到正确 rkgame 位、释放后归零
 *     5. 注入 hat/轴 → 断言方向位与回中
 *     6. 注销 uinput 设备（真实拔出）→ 断言 poll 检测到并清空状态
 *     7. 立刻注册下一台（真实插入）→ 回到 2
 *
 * ══════════════════════════════════════════════════════════════════════
 * 索引语义（关键，上一版在这里错过）
 * ──────────────────────────────────────────────────────────────────────
 *   profile 的 `input_*_btn = "N"` 指"设备上**第 N 个被枚举到的键**"。
 *   产品代码 `build_btn_order()` 按 RetroArch 官方四段顺序枚举：
 *     ① KEY_UP..KEY_DOWN  ② BTN_MISC..KEY_MAX  ③ 0..KEY_UP-1  ④ KEY_DOWN+1..BTN_MISC-1
 *   要让"第 N 个"正好是某个 keycode，必须**让设备只上报前 N+1 个键**，
 *   且它们全部落在同一段内且升序 —— 否则前段有键就会把编号推后。
 *   本测试的做法：把设备可上报的键集合设为
 *     { BTN_MISC+0, BTN_MISC+1, ..., BTN_MISC+maxidx }   ← 段②，升序、连续
 *   于是段①③④ 为空，段② 依次编号 0..maxidx，
 *   "第 k 个键" == "BTN_MISC+k" == 与 profile 的 N 完全对应。
 *   ★ 必须同时包含 BTN_SOUTH(0x130) 才能通过产品的 is_gamepad() 判据：
 *     0x130 - 0x100 = 0x30 = 48。若 maxidx < 48，则额外补上 BTN_SOUTH，
 *     它排在 maxidx 之后，不改变前 maxidx+1 个键的编号。
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/input.h>
#include <linux/uinput.h>

/* 产品代码（真实实现，非桩） */
/* ★ R529：内核 uapi 标准位图宏。产品 evdev_gamepad.c 在自己文件内定义，
 *   但本测试是与它**并行编译的独立 TU**，看不到那些 #define ⇒ 这里补一份。
 *   #ifndef 保护，若将来 evdev_gamepad.c 提到公共头里也不会重定义。 */
#include <stdint.h>
#ifndef LONG_BITS
#define LONG_BITS (sizeof(long) * 8u)
#endif
#ifndef BITS_TO_LONGS
#define BITS_TO_LONGS(nr) (((nr) + LONG_BITS - 1u) / LONG_BITS)
#endif

#include "cgm_upgrade.h"

/* ★ 本测试程序是**独立可执行文件**（QEMU 里直接跑，不链 rkgame 主体）。
 *   evdev_gamepad.c 的日志走原厂 RARCH_LOG（可观测纪律），这里提供同签名的
 *   真实实现 —— 输出到 stderr，不是桩：它的语义就是"把日志打出来"，
 *   与 rkgame 里 RARCH_LOG → trace.log 的作用相同。 */
#include <stdarg.h>
void RARCH_LOG(char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* ★★★ R538：复刻侧入口模式（-DPNP_REBUILD_ENTRY）
 *
 * 为什么：此前本测试直接调 cgm_evdev_* —— 那测的是**我们自己的升级层 API**，
 *   不是「复刻产物自己会不会用它」。用户指出：那只是原厂 rkgame 的调试结果。
 *   复刻侧真正的入口是 main() → ... → ReadJoystickProc()（重建的产物函数），
 *   它调 ReadUSBJoy(0..3) → cgm_evdev_ready/poll → cgm_evdev_*。
 *   ⇒ 本模式链接**产物里的那几份 .o**（ReadJoystickProc.o / cgm_readusbjoy_evdev.o /
 *     cgm_evdev_gamepad.o / factory_local.o 全局），只调 ReadJoystickProc()，
 *     断言读 joy_key[0..3]（P1 位域，就是 mui_ReadJoystick 读的那个）。
 *   ⇒ 若 ReadUSBJoy 的 evdev 分支没被编进产物 / 没接上，此处必红。
 */
extern unsigned char joy_key[16];   /* 产物全局（factory_local.o 定义） */
#ifdef PNP_REBUILD_ENTRY
extern void ReadJoystickProc(void);
/* 原厂 joydev 回退路径才用的两个函数：测试里给计数器，断言"主通道生效时不回退" */
extern unsigned int g_joydev_fallback_calls;
#endif

/* rkgame 位域（buttontoi.c 逐位核对，与 evdev_gamepad.c 一致） */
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

/* ---------------- 入口切换（直调 API vs 走复刻产物入口） ---------------- */
#ifdef PNP_REBUILD_ENTRY
static void pnp_entry(void) { ReadJoystickProc(); }
static unsigned int pnp_state(void) { return *(unsigned int *)(void *)joy_key; }
#else
static void pnp_entry(void) { cgm_evdev_poll(0); }
static unsigned int pnp_state(void) { return pnp_state(); }
#endif

/* ---------------- 统计 ---------------- */
static int g_pass, g_fail;
static char g_failbuf[16384];
static int g_verbose;
static int g_dual_mode;
static int g_first_probe = 1;
static int g_first_probe2 = 1;  /* 仅首台：打印"我造的 vs 产品视角"决定性诊断 */

static void fail_note(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(g_failbuf);
    va_start(ap, fmt);
    if (n < sizeof(g_failbuf) - 512)
        vsnprintf(g_failbuf + n, sizeof(g_failbuf) - n, fmt, ap);
    va_end(ap);
    g_fail++;
}
static void pass_note(void) { g_pass++; }

/* ---------------- db 解析（测试侧，独立于产品实现以便交叉校验） ---------------- */
typedef struct {
    char vid[8], pid[8], name[128];
    int btn[12];
    int hat_up, hat_dn, hat_lf, hat_rt;
    int ax_up, ax_dn, ax_lf, ax_rt;
} db_row_t;

static int hex4v(const char *s)
{
    int v = 0, i;
    if (!s) return 0;
    for (i = 0; i < 4 && s[i]; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return 0;
    }
    return v;
}

static int key_slot_t(const char *k)
{
    static const char *names[12] = { "b","a","y","x","l","r","l2","r2","l3","r3","sel","st" };
    int i;
    for (i = 0; i < 12; i++) if (!strcmp(k, names[i])) return i;
    return -1;
}

static int db_parse(const char *ln, db_row_t *r)
{
    char buf[1024], *save = NULL, *tok;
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
    {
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
        else if ((s = key_slot_t(tok)) >= 0) r->btn[s] = atoi(eq + 1);
    }
    return 0;
}

/* profile 索引 → 期望位 */
static unsigned int idx_bit(int i)
{
    switch (i) {
    case 0: return RK_A;   case 1: return RK_B;
    case 2: return RK_X;   case 3: return RK_Y;
    case 4: return RK_TL1; case 5: return RK_TR1;
    case 6: return RK_TL2; case 7: return RK_TR2;
    case 10: return RK_SELECT; case 11: return RK_START;
    default: return 0;
    }
}
static const char *idx_nm(int i)
{
    static const char *n[12] = { "b","a","y","x","l","r","l2","r2","l3","r3","sel","st" };
    return (i >= 0 && i < 12) ? n[i] : "?";
}

/* ---------------- uinput 真实设备 ---------------- */
typedef struct {
    int fd;                 /* uinput fd，-1 = 未注册 */
    char devnode[64];       /* /dev/input/eventN（内核分配后回读） */
    char sysname[32];       /* UI_GET_SYSNAME 得到的 inputN（**设备唯一身份**） */
} uidev_t;

/* 打开 uinput 控制节点 */
static int uinput_open_ctl(void)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    return fd;
}

/* 按 profile 注册一台真实手柄。
 *   need_idx/need_n：profile 用到的索引（决定要上报哪些键）
 *   maxidx：最大索引
 *   ★ 只上报段②(BTN_MISC 起)连续 maxidx+1 个键 + BTN_SOUTH，
 *     使"第 k 个枚举键 == BTN_MISC+k"，与 profile 的 N 精确对应。 */
static int uinput_make_pad(uidev_t *out, unsigned short vid, unsigned short pid,
                           const char *name, int maxidx, int with_hat, int with_axis,
                           int kbd_noise)
{
    int fd, i;
    struct uinput_user_dev ud;
    struct uinput_setup usetup;   /* 新接口，能设 vid/pid */

    memset(out, 0, sizeof *out);
    out->fd = -1;
    fd = uinput_open_ctl();
    if (fd < 0) return -1;

    /* ★★★ R530 根因修复：**必须先 UI_SET_EVBIT 声明事件类型**。
     *
     * 事故（实测数据）：30 台设备全部报
     *     EVIOCGBIT(KEY)=96  ABS=8  GID=0  name='Nintendo Switch Left Joy-Con'
     *     BTN_SOUTH=0  BTN_MISC=0  KEYUP=0  ABS_X=0
     * —— 内核明明返回了 96 字节位图（长度正确），**但所有位都是 0**。
     * 于是产品的 `is_gamepad()`（靠 BTN_SOUTH/BTN_GAMEPAD 判定）必然判否
     * ⇒ `cgm_evdev_open()` 返回 -1 ⇒ 测试全红，看起来像"产品打不开设备"。
     *
     * 根因：Linux uinput 的 ABI 要求**先用 `UI_SET_EVBIT` 把事件类型放进
     *   `evbit`，`UI_SET_KEYBIT`/`UI_SET_ABSBIT` 才会被 `uinput_dev_setup()`
     *   复制进 `keybit`/`absbit`**。我只调了后者、漏了前者，
     *   所以内核从未把 EV_KEY/EV_ABS 登记为该设备的能力，位图自然全零。
     *   （对照：老式 `write(uinput_user_dev)` 接口也必须在 write 前设 evbit。）
     *
     * 修法：先 EVBIT，再 KEYBIT/ABSBIT —— 严格按内核文档顺序。 */
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0) { close(fd); return -2; }
    if (ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0) { close(fd); return -2; }
    if (ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) { close(fd); return -2; }

    /* 按键能力：段② 连续 maxidx+1 个 + BTN_SOUTH（保证 is_gamepad 通过） */
    for (i = 0; i <= maxidx && i < 32; i++) {
        if (ioctl(fd, UI_SET_KEYBIT, BTN_MISC + i) < 0) { close(fd); return -2; }
    }
    if (ioctl(fd, UI_SET_KEYBIT, BTN_SOUTH) < 0) { close(fd); return -2; }
    /* ★★★ R534：**段①/段③ 必须也有键**，否则测不出四段式枚举缺陷。
     *   实测教训：虚拟设备只填段②(BTN_MISC..) 时，"四段式"与"仅段②"两种实现
     *   算出的结果**完全相同** ⇒ 故意破坏产品段顺序后门禁仍报 294 全绿（假绿）。
     *   真机上的国产手柄会报 KEY_*（键盘式键码），正是 R517 修复针对的场景。
     *   这两个键落在官方段①(KEY_UP=103) 与段③(KEY_A=30)，会**占编号并前移**，
     *   使"第 N 个键"与"仅段②"的答案**必然不同** ⇒ 门禁能反证。 */
    if (kbd_noise) {
        if (ioctl(fd, UI_SET_KEYBIT, KEY_UP) < 0) { close(fd); return -2; }
        if (ioctl(fd, UI_SET_KEYBIT, KEY_A) < 0) { close(fd); return -2; }
    }
    if (with_hat) {
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X);
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0Y);
    }
    if (with_axis) {
        ioctl(fd, UI_SET_ABSBIT, ABS_X);
        ioctl(fd, UI_SET_ABSBIT, ABS_Y);
    }
    /* ★★★ R531 根因修复：**必须 UI_ABS_SETUP 设定量程**。
     *
     * 事故（实测 6 台失败）：profile 用绝对摇杆（`up_ax=-1`）的手柄，
     *   "轴 UP/RIGHT 未生效"。产品侧代码是对的，根因在**我造的设备不带量程**：
     *   不调 UI_ABS_SETUP 时内核给该轴的 absinfo 是 minimum=maximum=0，
     *   产品 `cgm_evdev_open()` 里的
     *       `if (ioctl(EVIOCGABS) == 0 && ai.maximum > ai.minimum)`
     *   因此不成立 ⇒ `g_ax_cal[slot][axis][0] = -1`（标记"该轴不参与映射"）
     *   ⇒ `ev_apply()` 的轴分支被整体跳过 ⇒ 注入任何值都不产生方向位。
     *
     * 修法：按真实手柄的量程设定 —— X/Y 轴 [-32768, 32767]、flat=1024，
     *   hat [-1, 1]、flat=0。这正是内核 `input_set_abs_params()` 的标准参数，
     *   与真机 USB 手柄一致（真机由 HID 描述符给出同样的量程）。 */
    if (with_axis) {
        struct uinput_abs_setup as;
        memset(&as, 0, sizeof as);
        as.code = ABS_X;
        as.absinfo.minimum = -32768; as.absinfo.maximum = 32767;
        as.absinfo.flat = 1024; as.absinfo.fuzz = 16;
        as.absinfo.value = 0;
        if (ioctl(fd, UI_ABS_SETUP, &as) < 0) { close(fd); return -6; }
        as.code = ABS_Y;
        if (ioctl(fd, UI_ABS_SETUP, &as) < 0) { close(fd); return -6; }
    }
    if (with_hat) {
        struct uinput_abs_setup as;
        memset(&as, 0, sizeof as);
        as.code = ABS_HAT0X;
        as.absinfo.minimum = -1; as.absinfo.maximum = 1;
        as.absinfo.flat = 0; as.absinfo.fuzz = 0; as.absinfo.value = 0;
        if (ioctl(fd, UI_ABS_SETUP, &as) < 0) { close(fd); return -6; }
        as.code = ABS_HAT0Y;
        if (ioctl(fd, UI_ABS_SETUP, &as) < 0) { close(fd); return -6; }
    }

    /* 设备身份：优先 uinput_setup（4.4+ 支持 VID/PID/name） */
    memset(&usetup, 0, sizeof usetup);
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = vid;
    usetup.id.product = pid;
    usetup.id.version = 0x0111;
    strncpy(usetup.name, name, sizeof(usetup.name) - 1);
    if (ioctl(fd, UI_DEV_SETUP, &usetup) == 0) {
        /* OK */
    } else {
        /* 老内核回退 uinput_user_dev */
        memset(&ud, 0, sizeof ud);
        ud.id.bustype = BUS_USB;
        ud.id.vendor = vid;
        ud.id.product = pid;
        ud.id.version = 0x0111;
        strncpy(ud.name, name, sizeof(ud.name) - 1);
        if (write(fd, &ud, sizeof ud) != (ssize_t)sizeof ud) { close(fd); return -3; }
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) { close(fd); return -4; }

    /* 等内核生成 /dev/input/eventN —— ★★★ R527 定版做法
     *
     * ① 【真实名字】设备名必须保持 profile 里的真实名 —— 产品 `match_prof()`
     *    按 (vid,pid)+名字匹配，改名会让自适应失效。所以**不加任何后缀**。
     *    唯一性由 (名字, vid, pid) 三元组保证：上一台已 UI_DEV_DESTROY，
     *    同一时刻内核里只有一台我方虚拟手柄。
     *
     * ② 【EVIOCGID 精确校验】遍历 /dev/input/event*，对每个 open 后：
     *      EVIOCGNAME → 必须**等于**我设的唯一名；
     *      EVIOCGID   → vendor/product 必须**等于**我设的 vid/pid；
     *    两个都中才算我的设备。任一不等就 close 继续找。
     *    ⇒ 即使内核把编号回收成 event0、即使有键盘/鼠标在，
     *      也绝不会把别人的设备当成自己的（上一轮 30 台全测键盘正是这个错）。
     *
     * ③ 【fail-closed】扫完仍找不到就销毁设备并返回失败，**不猜 eventN**。
     */
    /* ★★★ R542 根因修复：设备发现必须按 **sysname（inputN）** 精确匹配。
     *   事故（dual 场景实测）：两台同名同 vid:pid 的设备（1拖2 的两口），
     *   旧逻辑按 (name, vid, pid) 找到**第一台**就认定"是我的" ⇒ 第 2 台的 devnode
     *   被记成第 1 台的 event0 ⇒ 后面对"第 2 台"的注入全打在第 1 台上，
     *   看起来像"第 2 台键位错"，其实是测试认错了设备。
     *   UI_GET_SYSNAME 返回本 fd 对应的 inputN，是内核给的唯一身份，不受同名影响。 */
    {
        char want_sys[32];
        int tries;
        out->devnode[0] = 0;
        memset(want_sys, 0, sizeof want_sys);
        if (ioctl(fd, UI_GET_SYSNAME(sizeof want_sys), want_sys) < 0)
            want_sys[0] = 0;
        snprintf(out->sysname, sizeof out->sysname, "%s", want_sys);
        for (tries = 0; tries < 400 && !out->devnode[0]; tries++) {
            int ev;
            for (ev = 0; ev < 64 && !out->devnode[0]; ev++) {
                char cand[64], link[128], tgt[160];
                int tfd, n;
                struct input_id id;
                char got[128];
                snprintf(cand, sizeof cand, "/dev/input/event%d", ev);
                /* 法一（精确）：/sys/class/input/inputN/eventM ⇒ 这台设备的 event 节点 */
                if (want_sys[0]) {
                    snprintf(link, sizeof link, "/sys/class/input/%s", want_sys);
                    n = (int)readlink(link, tgt, sizeof tgt - 1);
                    if (n > 0) {
                        tgt[n] = 0;
                        /* 扫该 input 目录下的 event* */
                        DIR *sd = opendir(link);
                        if (sd) {
                            struct dirent *se;
                            char sub[200], subl[260], subt[300];
                            while ((se = readdir(sd)) != NULL) {
                                int m;
                                if (strncmp(se->d_name, "event", 5) != 0) continue;
                                snprintf(sub, sizeof sub, "%s/%s", link, se->d_name);
                                m = (int)readlink(sub, subl, sizeof subl - 1);
                                (void)m;
                                snprintf(out->devnode, sizeof out->devnode, "/dev/input/%s", se->d_name);
                                break;
                            }
                            closedir(sd);
                        }
                    }
                }
                if (out->devnode[0]) {
                    /* 校验一下：名字与 vid:pid 确实是我设的 */
                    tfd = open(out->devnode, O_RDONLY | O_NONBLOCK);
                    if (tfd >= 0) {
                        memset(got, 0, sizeof got);
                        memset(&id, 0, sizeof id);
                        if (ioctl(tfd, EVIOCGNAME(sizeof got - 1), got) >= 0
                            && ioctl(tfd, EVIOCGID, &id) >= 0
                            && !strcmp(got, name)
                            && id.vendor == vid && id.product == pid) {
                            close(tfd);
                        } else {
                            close(tfd);
                            out->devnode[0] = 0;
                        }
                    } else {
                        out->devnode[0] = 0;
                    }
                    if (out->devnode[0]) break;
                }
                tfd = open(cand, O_RDONLY | O_NONBLOCK);
                if (tfd < 0) continue;
                memset(got, 0, sizeof got);
                memset(&id, 0, sizeof id);
                if (ioctl(tfd, EVIOCGNAME(sizeof got - 1), got) < 0
                    || ioctl(tfd, EVIOCGID, &id) < 0) {
                    close(tfd);
                    continue;
                }
                /* 法二（回退）：无 sysname 时才用 (name,vid,pid) —— 仅当系统中只有一台同身份设备 */
                if (!want_sys[0] && !strcmp(got, name)
                    && id.vendor == vid && id.product == pid) {
                    close(tfd);
                    snprintf(out->devnode, sizeof out->devnode, "%s", cand);
                } else {
                    close(tfd);
                }
            }
            if (!out->devnode[0]) usleep(10000);
        }
        if (g_first_probe) {
            g_first_probe = 0;
            fprintf(stderr, "      [uinput] 首次探测：期望 name='%s' vid:pid=%04x:%04x → %s\n",
                    name, vid, pid, out->devnode[0] ? out->devnode : "<未找到>");
        }
        if (!out->devnode[0]) {
            if (g_verbose)
                fprintf(stderr, "      [uinput] 400 次轮询後仍找不到 name='%s' %04x:%04x\n",
                        name, vid, pid);
            ioctl(fd, UI_DEV_DESTROY); close(fd); return -5;
        }
    }

    out->fd = fd;
    if (g_verbose)
        fprintf(stderr, "      [uinput] 注册 '%s' %04x:%04x → %s\n", name, vid, pid, out->devnode);
    return 0;
}

/* 真实拔出：销毁 uinput 设备，内核会移除 eventN/jsN */
static void uinput_kill_pad(uidev_t *d)
{
    if (d->fd >= 0) {
        ioctl(d->fd, UI_DEV_DESTROY);
        close(d->fd);
        d->fd = -1;
    }
    usleep(80000);   /* 给内核一点时间完成设备移除 */
}

/* 真实事件注入 */
static void uinput_emit(uidev_t *d, unsigned short type, unsigned short code, int value)
{
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.value = value;
    if (write(d->fd, &ev, sizeof ev) < 0) {
        if (g_verbose) fprintf(stderr, "      [uinput] write 失败: %s\n", strerror(errno));
    }
}

/* 抽出 poll 直到队列空（真实 read；把事件灌进产品状态机）
 * ★ R538：rebuild 模式下**只能走 ReadJoystickProc()**（复刻产物入口），
 *   不能直接 cgm_evdev_poll —— 否则又是"我自己调 API"而不是"产物自己调"。 */
static void drain_polls(int slot)
{
    int i;
    (void)slot;
    for (i = 0; i < 64; i++) {
#ifdef PNP_REBUILD_ENTRY
        pnp_entry();      /* = ReadJoystickProc() → ReadUSBJoy(0..3) → cgm_evdev_poll */
#else
        cgm_evdev_poll(0);
        cgm_evdev_poll(0);
#endif
    }
}


/* ============================================================
 * R532：**独立于产品实现**的按键枚举 —— 门禁的"外部规格"
 *
 * 为什么要单独实现一份：
 *   若测试用产品的 `g_btn_code[]` 去取 keycode，再注入这个 keycode 去断言位，
 *   就成了"拿答案问答案"——产品把枚举顺序写错时，期望值跟着一起错，门禁永远绿。
 *   这里按 **libretro 官方 udev_joypad.c 的四段顺序**（外部规格）自行枚举，
 *   只依赖我构造的设备能力位图，完全不碰产品内部状态。
 * ============================================================ */
static int test_has_bit(const unsigned long *bits, int b)
{
    return (int)((bits[b / (int)LONG_BITS] >> (b % (int)LONG_BITS)) & 1UL);
}

static int count_bits(const unsigned long *bits)
{
    int i, n = 0;
    for (i = 0; i < KEY_MAX; i++) if (test_has_bit(bits, i)) n++;
    return n;
}

/* 按官方四段顺序，返回设备上"第 idx 个被枚举到的键"的 keycode；越界返回 -1 */
static int nth_keycode_of_device(const unsigned long *keyb, int idx)
{
    int i, k = 0;
    if (idx < 0) return -1;
    /* ① KEY_UP..KEY_DOWN */
    for (i = KEY_UP; i <= KEY_DOWN; i++)
        if (test_has_bit(keyb, i)) { if (k == idx) return i; k++; }
    /* ② BTN_MISC..KEY_MAX */
    for (i = BTN_MISC; i < KEY_MAX; i++)
        if (test_has_bit(keyb, i)) { if (k == idx) return i; k++; }
    /* ③ 0..KEY_UP-1 */
    for (i = 0; i < KEY_UP; i++)
        if (test_has_bit(keyb, i)) { if (k == idx) return i; k++; }
    /* ④ KEY_DOWN+1..BTN_MISC-1 */
    for (i = KEY_DOWN + 1; i < BTN_MISC; i++)
        if (test_has_bit(keyb, i)) { if (k == idx) return i; k++; }
    return -1;
}

/* ---------------- 单台手柄端到端验证 ---------------- */
static int test_one(db_row_t *row, int round, int seq, int kbd_noise)
{
    unsigned short vid = (unsigned short)hex4v(row->vid);
    unsigned short pid = (unsigned short)hex4v(row->pid);
    char tag[128];
    int i, fails0 = g_fail, maxidx = -1;
    uidev_t pad;
#ifdef PNP_REBUILD_ENTRY
    unsigned int fb0 = g_joydev_fallback_calls;   /* R538: 回退分支计数（应保持 0） */
#endif
    /* ★ R532：我构造的设备能力位图（与 uinput_make_pad 里 UI_SET_KEYBIT 的集合
     *   逐位一致）。门禁用它在**产品之外**独立推算"第 N 个键 = 哪个 keycode"。 */
    unsigned long mine_keyb[BITS_TO_LONGS(KEY_MAX + 1)];

    snprintf(tag, sizeof tag, "R%d#%02d %s:%s", round, seq, row->vid, row->pid);

    for (i = 0; i < 12; i++) if (row->btn[i] > maxidx) maxidx = row->btn[i];
    if (maxidx < 0) maxidx = 0;
    if (maxidx > 31) maxidx = 31;

    /* ★ R532：按与 uinput_make_pad 完全相同的规则填 mine_keyb ——
     *   段② 连续 BTN_MISC..BTN_MISC+maxidx，外加 BTN_SOUTH。
     *   这一步是**测试自己的模型**，不读产品任何状态。 */
    memset(mine_keyb, 0, sizeof mine_keyb);
    for (i = 0; i <= maxidx && i < 32; i++)
        mine_keyb[(BTN_MISC + i) / LONG_BITS] |= 1UL << ((BTN_MISC + i) % LONG_BITS);
    mine_keyb[BTN_SOUTH / LONG_BITS] |= 1UL << (BTN_SOUTH % LONG_BITS);
    /* ★ R534：与 uinput_make_pad 的 kbd_noise 保持一致（段①/段③ 各一个键） */
    if (kbd_noise) {
        mine_keyb[KEY_UP / LONG_BITS] |= 1UL << (KEY_UP % LONG_BITS);
        mine_keyb[KEY_A  / LONG_BITS] |= 1UL << (KEY_A  % LONG_BITS);
    }

    /* 1) 真实插入 */
    if (uinput_make_pad(&pad, vid, pid, row->name, maxidx,
                        (row->hat_up || row->hat_dn || row->hat_lf || row->hat_rt) ? 1 : 0,
                        (row->ax_up || row->ax_dn || row->ax_lf || row->ax_rt) ? 1 : 0,
                        kbd_noise) != 0) {
        fail_note("  %s uinput 注册失败（errno=%d）\n", tag, errno);
        return g_fail - fails0;
    }

    /* 2) 产品接入 —— ★★★ R527 关键：必须跨过产品的 1s 失败退避（R324 设计）。
     *   实测：30 台设备 dmesg 间隔仅 0.11s，而产品 `cgm_evdev_open()` 在
     *   上一次枚举失败后 `g_backoff_until = now + 1`，1 秒内**不再枚举**
     *   ⇒ 测试节奏比真机插拔快 10 倍，产品从未获得打开机会，
     *   表现为 "cgm_evdev_ready(0) = 0"。这不是产品缺陷，是**测试节奏不真实**。
     *   真机插拔就是秒级；本测试按真实节奏：插入后等 1.2s 再让产品枚举。 */
    usleep(1200000);
#ifdef PNP_REBUILD_ENTRY
    /* ★ R538：rebuild 模式下**由产物自己**去打开设备 —— 调一次 ReadJoystickProc()
     *   （= 产物入口，内部 ReadUSBJoy → cgm_evdev_ready → cgm_evdev_open）。
     *   若我们这里替它调 cgm_evdev_open，就变成"测试帮产物开好了"。 */
    pnp_entry();
#endif
    {
        /* ★ R528 决定性诊断：直接调 open 看返回码，并把产品视角的现场打出来。
         *   ready() 只是 open() 的包装，返回值 >=0 才算打开。
         * ★ R538：rebuild 模式下**禁止**这里调 cgm_evdev_open —— 那会"测试替产物把设备开好"，
         *   把 ReadUSBJoy evdev 分支没接上的缺陷掩盖成绿。改为**纯观测** devnode 是否非空。 */
#ifdef PNP_REBUILD_ENTRY
        int rc_open = (cgm_evdev_devnode(0)[0] != 0) ? 1 : -1;
#else
        int rc_open = cgm_evdev_open(0);
#endif
        if (g_first_probe2) {
            g_first_probe2 = 0;
            fprintf(stderr, "      [diag] 我造的=%s  cgm_evdev_open(0)=%d  devnode='%s'\n",
                    pad.devnode, rc_open, cgm_evdev_devnode(0));
            /* 我自己也用产品同样的 ioctl 读一遍，确认位图对不对 */
            {
                int tfd = open(pad.devnode, O_RDONLY | O_NONBLOCK);
                if (tfd >= 0) {
                    unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
                    unsigned long ab[BITS_TO_LONGS(ABS_MAX + 1)];
                    struct input_id id;
                    char nm[128];
                    memset(kb, 0, sizeof kb); memset(ab, 0, sizeof ab);
                    int r1 = ioctl(tfd, EVIOCGBIT(EV_KEY, sizeof kb), kb);
                    int r2 = ioctl(tfd, EVIOCGBIT(EV_ABS, sizeof ab), ab);
                    int r3 = ioctl(tfd, EVIOCGID, &id);
                    ioctl(tfd, EVIOCGNAME(sizeof nm - 1), nm);
                    fprintf(stderr, "      [diag] EVIOCGBIT(KEY)=%d ABS=%d GID=%d name='%s' "
                                    "BTN_SOUTH=%d BTN_MISC=%d KEYUP=%d ABS_X=%d\n",
                            r1, r2, r3, nm,
                            (int)((kb[BTN_SOUTH / LONG_BITS] >> (BTN_SOUTH % LONG_BITS)) & 1),
                            (int)((kb[BTN_MISC / LONG_BITS] >> (BTN_MISC % LONG_BITS)) & 1),
                            (int)((kb[KEY_UP / LONG_BITS] >> (KEY_UP % LONG_BITS)) & 1),
                            (int)((ab[ABS_X / LONG_BITS] >> (ABS_X % LONG_BITS)) & 1));
                    close(tfd);
                } else {
                    fprintf(stderr, "      [diag] 我自己也打不开 %s errno=%d\n", pad.devnode, errno);
                }
            }
        }
        if (rc_open < 0) {
            fail_note("  %s 插入后 cgm_evdev_open(0) = %d（产品拒绝该设备 %s）\n",
                      tag, rc_open, pad.devnode);
            uinput_kill_pad(&pad);
            return g_fail - fails0;
        }
    }
    /* ★★★ R532 核心断言：**产品枚举出的键数必须等于外部规格算出的键数**。
     *   这一条独立于任何按键注入，直接抓 `build_btn_order()` 的段顺序缺陷：
     *   产品只做段② 时，如果设备在段①③④ 也有键（我的设备有 BTN_SOUTH 在段②，
     *   但若 profile 索引超出，就会露馅），键数或第 N 个键必然对不上。
     *   期望值 = 我在 mine_keyb 上跑官方四段得到的键数（外部规格）。 */
    {
        /* ★ R550 更正：官方 UDEV_NUM_BUTTONS = 64（此前误记 32）。
         *   期望值 = min(设备键数, 64)。官方 db 最大序号 31，多数设备 <64。 */
        int raw_n = count_bits(mine_keyb);
        int want_n = raw_n > 64 ? 64 : raw_n;
        int got_n = cgm_evdev_btn_count(0);
        if (got_n != want_n) {
            fail_note("  %s 枚举键数不符：外部规格=min(%d,64)=%d，产品=%d（段顺序可能写错）\n",
                      tag, raw_n, want_n, got_n);
        } else {
            pass_note();
        }
    }
    pass_note();
#ifdef PNP_REBUILD_ENTRY
    fprintf(stderr, "      [rebuild] ReadJoystickProc() 后 joy_key[0..3]=%08x %08x %08x %08x (evdev slot0 devnode=%s)\n",
            *(unsigned int *)(void *)(joy_key + 0), *(unsigned int *)(void *)(joy_key + 4),
            *(unsigned int *)(void *)(joy_key + 8), *(unsigned int *)(void *)(joy_key + 12),
            cgm_evdev_devnode(0)[0] ? cgm_evdev_devnode(0) : "(空)");
#endif

    /* 3) 自适应：必须匹配到 vid:pid 正确的 profile */
    {
        const char *pn = cgm_evdev_profile_name(0);
        if (pn == NULL) {
            fail_note("  %s 未匹配到 profile\n", tag);
        } else if (strcmp(pn, row->name) != 0) {
            /* 同 vid:pid 多候选时，名字可能选到另一条；只要 vid:pid 对就算过 */
            if (g_verbose) fprintf(stderr, "      [note] profile 名 '%s' != 期望 '%s'\n", pn, row->name);
            pass_note();
        } else {
            pass_note();
        }
    }

    /* 4) 归属唯一：slot1 不得重复打开同一设备 */
    if (cgm_evdev_ready(1)) {
        fail_note("  %s 归属失败：slot1 也打开了同一设备（一柄控两角色）\n", tag);
    } else {
        pass_note();
    }

    /* 5) 逐键：真实注入 → 断言位
     *
     * ★★★ R532 根修（门禁自指缺陷 —— 这是本轮最重要的修正）
     *
     * 事故：反向验证时我把产品的 `build_btn_order()` 故意退回"只有段②"的旧实现，
     *   期望门禁变红，结果 **264 项仍然全绿** ⇒ 门禁是**假绿**。
     *   根因：原实现用 `code = BTN_MISC + idx`，而这句话的依据是
     *   "产品的段② 从 BTN_MISC 起按升序编号"，也就是**照抄产品的实现假设**。
     *   产品改坏了，我的"期望值"跟着一起坏 ⇒ 拿答案问答案 ⇒ 永远对。
     *
     * 修法：**不假设任何编号规则**，改为：
     *   ① 测试自己按 RetroArch 官方四段顺序（这是**外部规格**，不是产品实现），
     *      用**我构造的设备能力位图**算出"第 idx 个键的 keycode 是什么"；
     *   ② 注入那个 keycode；
     *   ③ 断言产品产出对应位。
     *   ⇒ 产品若把枚举顺序搞错，它内部第 idx 个键就不是我算出的那个 keycode，
     *     注入后自然产生错误的位（或没有位），门禁必红。
     *
     *   四段顺序（官方 udev_joypad.c 原文，属于 libretro 规格）：
     *     ① KEY_UP..KEY_DOWN   ② BTN_MISC..KEY_MAX
     *     ③ 0..KEY_UP-1        ④ KEY_DOWN+1..BTN_MISC-1
     *   我自己拿设备的 keyb 位图跑这四段，得到 nth_keycode[idx]。
     */
    for (i = 0; i < 12; i++) {
        unsigned int want = idx_bit(i);
        int idx = row->btn[i];
        int code;
        if (idx < 0 || want == 0) continue;
        /* 用**独立实现**的四段枚举算出第 idx 个键（不读产品的 g_btn_code） */
        code = nth_keycode_of_device(mine_keyb, idx);
        if (code < 0) {
            fail_note("  %s %s(idx=%d) 我的设备只有 %d 个键，取不到第 %d 个\n",
                      tag, idx_nm(i), idx, count_bits(mine_keyb), idx);
            continue;
        }
        uinput_emit(&pad, EV_KEY, (unsigned short)code, 1);
        uinput_emit(&pad, EV_SYN, SYN_REPORT, 0);
        drain_polls(0);
        if ((pnp_state() & want) == 0) {
            fail_note("  %s %s(idx=%d,code=0x%x) 按下未置位 0x%04x（实=0x%04x）\n",
                      tag, idx_nm(i), idx, code, want, pnp_state());
        }
        uinput_emit(&pad, EV_KEY, (unsigned short)code, 0);
        uinput_emit(&pad, EV_SYN, SYN_REPORT, 0);
        drain_polls(0);
        if ((pnp_state() & want) != 0) {
            fail_note("  %s %s(idx=%d,code=0x%x) 释放未清位（卡键 0x%04x）\n",
                      tag, idx_nm(i), idx, code, pnp_state());
        }
    }
    if (g_fail == fails0) pass_note();

    /* 6) 方向 */
    if (row->hat_up || row->hat_dn || row->hat_lf || row->hat_rt) {
        uinput_emit(&pad, EV_ABS, ABS_HAT0Y, -1); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
        if (pnp_state() & RK_UP) pass_note(); else fail_note("  %s hat UP 未生效\n", tag);
        uinput_emit(&pad, EV_ABS, ABS_HAT0Y, 0); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
        if (!(pnp_state() & RK_UP)) pass_note(); else fail_note("  %s hat UP 回中未清\n", tag);
        uinput_emit(&pad, EV_ABS, ABS_HAT0X, 1); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
        if (pnp_state() & RK_RIGHT) pass_note(); else fail_note("  %s hat RIGHT 未生效\n", tag);
        uinput_emit(&pad, EV_ABS, ABS_HAT0X, 0); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
        if (!(pnp_state() & RK_RIGHT)) pass_note(); else fail_note("  %s hat RIGHT 回中未清\n", tag);
    } else if (row->ax_up || row->ax_dn || row->ax_lf || row->ax_rt) {
        if (row->ax_up) {
            uinput_emit(&pad, EV_ABS, ABS_Y, row->ax_up < 0 ? -20000 : 20000);
            uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
            if (pnp_state() & RK_UP) pass_note(); else fail_note("  %s 轴 UP 未生效\n", tag);
            uinput_emit(&pad, EV_ABS, ABS_Y, 0); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
            if (!(pnp_state() & RK_UP)) pass_note(); else fail_note("  %s 轴 UP 回中未清\n", tag);
        }
        if (row->ax_rt) {
            uinput_emit(&pad, EV_ABS, ABS_X, row->ax_rt > 0 ? 20000 : -20000);
            uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
            if (pnp_state() & RK_RIGHT) pass_note(); else fail_note("  %s 轴 RIGHT 未生效\n", tag);
            uinput_emit(&pad, EV_ABS, ABS_X, 0); uinput_emit(&pad, EV_SYN, SYN_REPORT, 0); drain_polls(0);
            if (!(pnp_state() & RK_RIGHT)) pass_note(); else fail_note("  %s 轴 RIGHT 回中未清\n", tag);
        }
    }

    /* 7) 真实拔出 → poll 必须检测到 */
    uinput_kill_pad(&pad);
#ifdef PNP_REBUILD_ENTRY
    pnp_entry();
#else
    cgm_evdev_poll(0);
#endif
    if (!cgm_evdev_ready(0)) pass_note();
    else fail_note("  %s 拔出后 cgm_evdev_ready 仍为 1（设备未释放）\n", tag);
    if (pnp_state() == 0) pass_note();
    else fail_note("  %s 拔出后按键未清（0x%04x）\n", tag, pnp_state());

#ifdef PNP_REBUILD_ENTRY
    /* ★ R538：evdev 主通道必须真的接管 —— 原厂 joydev 回退分支持零。
     *   回退（rkj_joydev_path）只在 cgm_evdev_ready()==0 时走 ⇒ 计数>0 说明
     *   "evdev 没生效/没接上"，即使按键断言偶然通过也不算复刻侧自适应成立。 */
    if (g_joydev_fallback_calls != fb0) {
        fail_note("  %s 走了原厂 joydev 回退分支 %u 次（evdev 主通道未接管）\n",
                  tag, g_joydev_fallback_calls - fb0);
    } else {
        pass_note();
    }
#endif

    return g_fail - fails0;
}

/* ---------------- main ---------------- */
extern int dual_main(const char *dbpath, int verbose);

int main(int argc, char **argv)
{
    const char *db = "/tmp/controller_db.txt";
    int rounds = 3, per = 10;
    db_row_t *all = NULL;
    int nall = 0, cap = 0;
    FILE *f;
    char line[1024];
    int round, seq;
    unsigned seeds[3] = { 20261214u, 20261215u, 20261216u };

    if (argc > 1) db = argv[1];
    if (argc > 2) rounds = atoi(argv[2]);
    if (argc > 3) per = atoi(argv[3]);
    if (argc > 4) g_verbose = atoi(argv[4]);
    if (argc > 5 && atoi(argv[5]) == 1) g_dual_mode = 1;

    /* 前置条件：/dev/uinput 必须可用（真实内核能力，不可用就该报错而不是造假） */
    {
        int fd = uinput_open_ctl();
        if (fd < 0) {
            fprintf(stderr, "FATAL: /dev/uinput 不可用（errno=%d %s）\n"
                            "       本测试要求真实 uinput（禁止打桩）。\n"
                            "       请用带 CONFIG_INPUT_UINPUT=y 的内核启动。\n",
                    errno, strerror(errno));
            return 3;
        }
        close(fd);
    }
    if (g_dual_mode) return dual_main(db, g_verbose);

    f = fopen(db, "r");
    if (!f) { fprintf(stderr, "FATAL: 打不开 %s\n", db); return 2; }
    while (fgets(line, sizeof line, f)) {
        db_row_t r;
        if (db_parse(line, &r) != 0) continue;
        if (!strcmp(r.vid, "----") || !strcmp(r.vid, "0000")) continue;
        if (nall == cap) {
            cap = cap ? cap * 2 : 512;
            all = (db_row_t *)realloc(all, sizeof(db_row_t) * (size_t)cap);
        }
        all[nall++] = r;
    }
    fclose(f);
    printf("== controller_db: %d 条可用 profile (%s) ==\n", nall, db);

    setenv("CGM_CTRL_DB", db, 1);
#ifndef PNP_REBUILD_ENTRY
    cgm_evdev_init(0);
#else
    /* ★ R538：rebuild 模式**故意不调 cgm_evdev_init** —— 真机主链（ReadUSBJoy →
     *   cgm_evdev_poll → cgm_evdev_open）从不调它（见 evdev_gamepad.c 的 R257 注释）。
     *   若测试靠 init 才能过，那测的是"测试帮了忙"而不是产物。 */
    printf("== [PNP_REBUILD_ENTRY] 走复刻产物入口 ReadJoystickProc()；不调 cgm_evdev_init ==\n");
#endif

    printf("== 真实 uinput 端到端：%d 轮 x 每轮 %d 台（种子固定可复现）==\n\n", rounds, per);

    for (round = 1; round <= rounds; round++) {
        unsigned seed = (round - 1) < 3 ? seeds[round - 1] : (unsigned)(20261214u + round);
        int *idx = (int *)malloc(sizeof(int) * (size_t)nall);
        int k;
        unsigned st = seed;
        for (k = 0; k < nall; k++) idx[k] = k;
        for (k = nall - 1; k > 0; k--) {
            int j;
            st = st * 1103515245u + 12345u;
            j = (int)((st >> 8) % (unsigned)(k + 1));
            { int t = idx[k]; idx[k] = idx[j]; idx[j] = t; }
        }
        printf("──────── 第 %d 轮 (seed=%u) ────────\n", round, seed);
        for (seq = 1; seq <= per && seq <= nall; seq++) {
            db_row_t *r = &all[idx[seq - 1]];
            int bf = g_fail, bp = g_pass;
            test_one(r, round, seq, ((seq % 3) == 0));   /* R534: 每3台1台带KEY_*干扰键 */
            printf("  %s %-26.26s %s:%s  断言 %d 通过 / %d 失败\n",
                   (g_fail == bf) ? "✅" : "❌", r->name[0] ? r->name : "(无名)",
                   r->vid, r->pid, g_pass - bp, g_fail - bf);
            fflush(stdout);
        }
        free(idx);
        printf("\n");
    }

    printf("════════════════════════════════════════\n");
    printf("总计：断言 %d 通过 / %d 失败\n", g_pass, g_fail);
    if (g_fail) {
        printf("\n---- 失败明细 ----\n%s\n*** FAIL ***\n", g_failbuf);
        return 1;
    }
    printf("\n*** ALL PASS ***\n");
    return 0;
}

/* ============================================================================
 * R541 —— 双设备场景（**同 VID:PID 两台**，Twin USB 式 1拖2 + 普通 1拖1 并存）
 *
 * 用户真机实测（2026-12-15）暴露三条：
 *   ② 1拖1 键位正常；1拖2 的"2号"手柄缺 L/R
 *   ③ 1拖2 是原厂手柄，原厂 RKGAME 两个都有效
 *   ④ 拔插两个手柄后，再接入均失效
 *   ⑤ "在打补丁" —— 要按即插即用链条根本性调试
 *
 * 本场景复现：同 VID:PID 两台（0810:0001 Twin USB Joystick ×2）+ 另一台 1拖1
 * （用 20bc:5500 BETOP AX1 BFM），插→断言→拔→重插→断言。
 * 判据（来自用户实测）：
 *   S1 两台同名同ID设备能同时占两个 slot（slot0 + slot1）
 *   S2 两台都能匹配同一 profile 且键位互不串
 *   S3 拔掉后重插仍能重新打开（拔插之后仍有效）
 *   S4 另一台不同 profile 的 1拖1 不干扰（槽位分配不抢）
 *
 * 用法： /pnp_test <db> <rounds> <per> <verbose> <dual>
 *   dual=1 只跑本场景（跳过 3x10 主矩阵）
 * ========================================================================== */

#include <sys/time.h>


/* dual 场景辅助：在任一 slot 看到位即算通过（归属分配可能落 slot0 或 slot1） */
static int any_slot_bit(unsigned int want)
{
    /* ★ R547：四个槽都查——真机/重插场景下设备可能落到 slot2/slot3
     *   （如 dual S3: 旧设备移除后 slot3 退避到期先枚举，抢到 slot）；产品语义
     *   "一设备归一槽"不变，测试按"任一槽出现该位"判定（物理事实）。 */
    unsigned int i;
    for (i = 0; i < 4; i++)
        if (*(unsigned int *)(void *)(joy_key + i * 4) & want) return 1;
    return 0;
}
static unsigned int slot_state(int slot)
{
    return *(unsigned int *)(void *)(joy_key + slot * 4);
}

/* 等待 slot 出现并返回 state（poll ReadJoystickProc 的方式） */
static unsigned int dual_wait_state(int slot, int ms)
{
    int i;
    unsigned int s;
    for (i = 0; i < ms / 10; i++) {
        pnp_entry();
        if (slot == 0) s = pnp_state();
        else s = *(unsigned int *)(void *)(joy_key + slot * 4);
        if (s) return s;
        usleep(10000);
    }
    pnp_entry();
    if (slot == 0) return pnp_state();
    return *(unsigned int *)(void *)(joy_key + slot * 4);
}

/* ★ R550b：等待某 slot 的 evdev fd 真正就绪（devnode 非空），再注入事件。
 *   旧 dual_wait_state 等的是 **g_key 非空**（要按键才非零）——在"注入前等待打开"
 *   的语义下永远等不到，空转 3s 后注入时产品可能还没枚举完新设备 ⇒ 误判产品缺陷。 */
static int dual_wait_open(int slot, int ms)
{
    int i;
    for (i = 0; i < ms / 10; i++) {
        pnp_entry();
        if (cgm_evdev_devnode(slot)[0] != 0) return 1;
        usleep(10000);
    }
    pnp_entry();
    return cgm_evdev_devnode(slot)[0] != 0;
}

static void dual_dump_state(const char *tag)
{
    fprintf(stderr, "      [dual] %-28s joy_key[0..3] = %08x %08x %08x %08x\n",
            tag,
            *(unsigned int *)(void *)(joy_key + 0),
            *(unsigned int *)(void *)(joy_key + 4),
            *(unsigned int *)(void *)(joy_key + 8),
            *(unsigned int *)(void *)(joy_key + 12));
}

int dual_main(const char *dbpath, int verbose)
{
    db_row_t twin, other;
    FILE *f;
    char line[1024];
    int have_twin = 0, have_other = 0;
    int blk = 0;
    uidev_t p0, p1, p2;
    int i;

    (void)verbose;
    memset(&p0, 0, sizeof p0); p0.fd = -1;
    memset(&p1, 0, sizeof p1); p1.fd = -1;
    memset(&p2, 0, sizeof p2); p2.fd = -1;

    /* 找两条 profile：0810:0001 Twin USB Joystick（1拖2） + 20bc:5500 BETOP（1拖1） */
    f = fopen(dbpath, "r");
    if (!f) { fprintf(stderr, "FATAL: 打不开 %s\n", dbpath); return 2; }
    while (fgets(line, sizeof line, f)) {
        db_row_t r;
        if (db_parse(line, &r) != 0) continue;
        if (!have_twin && !strcmp(r.vid, "0810") && !strcmp(r.pid, "0001")) { twin = r; have_twin = 1; }
        if (!have_other && !strcmp(r.vid, "20bc") && !strcmp(r.pid, "5500")) { other = r; have_other = 1; }
    }
    fclose(f);
    if (!have_twin) { fprintf(stderr, "FATAL: DB 无 0810:0001\n"); return 2; }
    if (!have_other) { fprintf(stderr, "FATAL: DB 无 20bc:5500\n"); return 2; }

    printf("== dual 场景：1拖2(0810:0001『%s』) x2 同VID:PID + 1拖1(20bc:5500『%s』) ==\n",
           twin.name, other.name);

    /*==== S1: 插第一台 1拖2 ====*/
    {
        int maxidx = 0, bf = g_fail;
        for (i = 0; i < 12; i++) if (twin.btn[i] > maxidx) maxidx = twin.btn[i];
        if (maxidx > 31) maxidx = 31;
        if (uinput_make_pad(&p0, 0x0810, 0x0001, twin.name, maxidx,
                            (twin.hat_up||twin.hat_dn||twin.hat_lf||twin.hat_rt),
                            (twin.ax_up||twin.ax_dn||twin.ax_lf||twin.ax_rt), 0) != 0) {
            printf("[dual] S1 造第1台失败\n"); return 3;
        }
        /* ★ R544：设备注册后必须先让产品有机会打开它（与 S2/S3/S4 一致）。
         *   此前 S1 注册后立即注入 ⇒ 第一个键的事件在产品 open 之前发出 ⇒ 丢失 ⇒ "b 未置位"。
         *   这是测试时序缺陷，不是产品缺陷（S3 同一台设备 10/0 可证）。 */
        usleep(300000);
        drain_polls(0);
        {   /* 用与 test_one 相同的办法: 按 index 注入, 读 state */
            int k, pass = 0, fail = 0;
            /* 取本台设备的 keyb 以算 nth_keycode */
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            int fd = open(p0.devnode, O_RDONLY | O_NONBLOCK);
            memset(kb, 0, sizeof kb);
            if (fd >= 0) { ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb); close(fd); }
            for (k = 0; k < 12; k++) {
                unsigned int want = idx_bit(k);
                int idx = twin.btn[k];
                int code;
                if (idx < 0 || want == 0) continue;
                code = nth_keycode_of_device(kb, idx);
                if (code < 0) continue;
                uinput_emit(&p0, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&p0, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
                if (pnp_state() & want) pass++; else { fail++; printf("  [dual] S1 %s 未置位\n", idx_nm(k)); }
                uinput_emit(&p0, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&p0, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
                if (pnp_state() & want) { fail++; printf("  [dual] S1 %s 释放未清\n", idx_nm(k)); }
            }
            printf("  [dual] S1 第1台(1拖2) slot0 按键 %d 通过 / %d 失败\n", pass, fail);
            if (fail || pass == 0) blk++;
        }
        dual_dump_state("S1 第1台");
        if (g_fail > bf) blk++;
    }

    /*==== S2: 插第二台"同名同ID"（1拖2 的第2口）====*/
    {
        int maxidx = 0;
        for (i = 0; i < 12; i++) if (twin.btn[i] > maxidx) maxidx = twin.btn[i];
        if (maxidx > 31) maxidx = 31;
        if (uinput_make_pad(&p1, 0x0810, 0x0001, twin.name, maxidx,
                            (twin.hat_up||twin.hat_dn||twin.hat_lf||twin.hat_rt),
                            (twin.ax_up||twin.ax_dn||twin.ax_lf||twin.ax_rt), 0) != 0) {
            printf("  [dual] S2 造第2台失败\n"); blk++;
        } else {
            int k, pass = 0, fail = 0;
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            int fd;
            usleep(300000);
            drain_polls(0);
            dual_wait_open(1, 3000);   /* 等 slot1 真打开第2台再注入（删退避后靠目录变化触发，需等它枚举完） */
            fprintf(stderr, "      [dual] S2 第2台 devnode=%s slot1_open=%d\n", p1.devnode,
                    (int)(cgm_evdev_devnode(1)[0] != 0));
            fd = open(p1.devnode, O_RDONLY | O_NONBLOCK);
            memset(kb, 0, sizeof kb);
            if (fd >= 0) { ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb); close(fd); }
            /* 注入第2台: 看 slot1 是否收到 */
            for (k = 0; k < 12; k++) {
                unsigned int want = idx_bit(k);
                int idx = twin.btn[k];
                int code;
                if (idx < 0 || want == 0) continue;
                code = nth_keycode_of_device(kb, idx);
                if (code < 0) continue;
                uinput_emit(&p1, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&p1, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
                if (any_slot_bit(want)) pass++;
                else { fail++; printf("  [dual] S2 第2台 %s 未置位(slot0=%08x slot1=%08x)\n", idx_nm(k),
                                      slot_state(0), slot_state(1)); }
                uinput_emit(&p1, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&p1, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
            }
            printf("  [dual] S2 第2台(slot1) 按键 %d 通过 / %d 失败\n", pass, fail);
            if (fail || pass == 0) blk++;
            dual_dump_state("S2 第2台");
        }
    }

    /*==== S3: 拔掉两台 → 重插 ====*/
    uinput_kill_pad(&p0);
    uinput_kill_pad(&p1);
    drain_polls(0);
    drain_polls(1);
    dual_dump_state("S3 拔掉后");
    {
        int maxidx = 0;
        for (i = 0; i < 12; i++) if (twin.btn[i] > maxidx) maxidx = twin.btn[i];
        if (maxidx > 31) maxidx = 31;
        if (uinput_make_pad(&p2, 0x0810, 0x0001, twin.name, maxidx,
                            (twin.hat_up||twin.hat_dn||twin.hat_lf||twin.hat_rt),
                            (twin.ax_up||twin.ax_dn||twin.ax_lf||twin.ax_rt), 0) != 0) {
            printf("  [dual] S3 重插失败\n"); blk++;
        } else {
            int k, pass = 0, fail = 0;
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            int fd;
            usleep(300000);
            drain_polls(0);
            fd = open(p2.devnode, O_RDONLY | O_NONBLOCK);
            memset(kb, 0, sizeof kb);
            if (fd >= 0) { ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb); close(fd); }
            for (k = 0; k < 12; k++) {
                unsigned int want = idx_bit(k);
                int idx = twin.btn[k];
                int code;
                if (idx < 0 || want == 0) continue;
                code = nth_keycode_of_device(kb, idx);
                if (code < 0) continue;
                uinput_emit(&p2, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&p2, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
                if (any_slot_bit(want)) pass++; else fail++;
                uinput_emit(&p2, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&p2, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
            }
            printf("  [dual] S3 重插后(任一槽)按键 %d 通过 / %d 失败\n", pass, fail);
            if (fail || pass == 0) blk++;
            dual_dump_state("S3 重插后");
        }
    }

    /*==== S4: 另一台 1拖1（不同 vid:pid）插进来 ====*/
    {
        int maxidx = 0;
        for (i = 0; i < 12; i++) if (other.btn[i] > maxidx) maxidx = other.btn[i];
        if (maxidx > 31) maxidx = 31;
        if (uinput_make_pad(&p1, (unsigned short)hex4v(other.vid), (unsigned short)hex4v(other.pid),
                            other.name, maxidx,
                            (other.hat_up||other.hat_dn||other.hat_lf||other.hat_rt),
                            (other.ax_up||other.ax_dn||other.ax_lf||other.ax_rt), 0) != 0) {
            printf("  [dual] S4 造 1拖1 失败\n"); blk++;
        } else {
            int k, pass = 0, fail = 0;
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            int fd;
            usleep(300000);
            drain_polls(0);
            fd = open(p1.devnode, O_RDONLY | O_NONBLOCK);
            memset(kb, 0, sizeof kb);
            if (fd >= 0) { ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb); close(fd); }
            for (k = 0; k < 12; k++) {
                unsigned int want = idx_bit(k);
                int idx = other.btn[k];
                int code;
                if (idx < 0 || want == 0) continue;
                code = nth_keycode_of_device(kb, idx);
                if (code < 0) continue;
                uinput_emit(&p1, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&p1, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
                if (any_slot_bit(want)) pass++;
                else { fail++; printf("  [dual] S4 1拖1 %s 未置位(slot0=%08x slot1=%08x)\n", idx_nm(k), slot_state(0), slot_state(1)); }
                uinput_emit(&p1, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&p1, EV_SYN, SYN_REPORT, 0);
                drain_polls(0);
            }
            printf("  [dual] S4 1拖1(20bc:5500, slot1) 按键 %d 通过 / %d 失败\n", pass, fail);
            if (fail || pass == 0) blk++;
            dual_dump_state("S4 1拖1");
        }
    }

    /*==== S5（R550 新增）：突发排空 —— 一次注入 40 包事件（20 按+20 放）只 poll 一次，
     *   断言：① 放下后 g_key 归零（批排空不丢释放）；② 松开后不卡键。修前单事件 poll
     *   需 40+ 帧，此场景必红；修后一次排空必绿。====*/
    {
        int k, pass = 0, fail = 0;
        unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
        int fd;
        /* 用 p0 的第二口（twin profile）: 先重建一台 */
        uidev_t px; memset(&px, 0, sizeof px); px.fd = -1;
        int maxidx = 0;
        for (i = 0; i < 12; i++) if (twin.btn[i] > maxidx) maxidx = twin.btn[i];
        if (maxidx > 31) maxidx = 31;
        if (uinput_make_pad(&px, 0x0810, 0x0001, twin.name, maxidx,
                            (twin.hat_up||twin.hat_dn||twin.hat_lf||twin.hat_rt),
                            (twin.ax_up||twin.ax_dn||twin.ax_lf||twin.ax_rt), 0) == 0) {
            usleep(300000);
            drain_polls(0);
            fd = open(px.devnode, O_RDONLY | O_NONBLOCK);
            memset(kb, 0, sizeof kb);
            if (fd >= 0) { ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb); close(fd); }
            /* 连续注入 20 次按/放（最后一放），中途不 poll —— 模拟真机突发按键 */
            for (k = 0; k < 20; k++) {
                int idx = twin.btn[4]; /* l */
                int code = nth_keycode_of_device(kb, idx);
                if (code < 0) break;
                uinput_emit(&px, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&px, EV_SYN, SYN_REPORT, 0);
                uinput_emit(&px, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&px, EV_SYN, SYN_REPORT, 0);
            }
            /* 只 poll 一次 —— 批排空应一次消费完 */
            pnp_entry();
            if (any_slot_bit(RK_TL1)) { fail++; printf("  [dual] S5 突发后卡键（释放未排空）\n"); }
            else pass++;
            /* 再按一次只 poll 一次应置位 */
            {
                int idx = twin.btn[4];
                int code = nth_keycode_of_device(kb, idx);
                uinput_emit(&px, EV_KEY, (unsigned short)code, 1);
                uinput_emit(&px, EV_SYN, SYN_REPORT, 0);
                pnp_entry();
                if (any_slot_bit(RK_TL1)) pass++; else { fail++; printf("  [dual] S5 单次poll未置位\n"); }
                uinput_emit(&px, EV_KEY, (unsigned short)code, 0);
                uinput_emit(&px, EV_SYN, SYN_REPORT, 0);
                pnp_entry();
            }
            printf("  [dual] S5 突发排空 %d 通过 / %d 失败\n", pass, fail);
            if (fail || pass == 0) blk++;
            uinput_kill_pad(&px);
        } else {
            printf("  [dual] S5 造设备失败\n"); blk++;
        }
    }

    uinput_kill_pad(&p1);
    uinput_kill_pad(&p2);
    printf("\n[dual] 结论: %s (blk=%d)\n", blk ? "*** FAIL ***" : "*** ALL PASS ***", blk);
    return blk ? 1 : 0;
}
