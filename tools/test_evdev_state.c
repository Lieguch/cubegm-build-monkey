/* ============================================================
 * test_evdev_state.c —— R322 evdev 事件状态机离线单元门禁
 * 直接 #include 源文件以访问 static 状态；不开真实设备，纯逻辑注入。
 * 背景：16 号真机 trace 证实旧状态机把"释放/回中"事件丢弃 ⇒ 方向键永久卡死
 *      （tag=K 358/358 恒 0x40）。本门禁保证：任何按键/方向"按下→释放"必须归零。
 * 用法：zig cc tools/test_evdev_state.c -o /tmp/t && /tmp/t   （host linux）
 *      或 zig cc -target arm-linux-gnueabihf -c（语法检查）
 * ============================================================ */
#include <stdio.h>
#include <string.h>
#include "../src/upgrade/evdev_gamepad.c"

static int fails = 0;
#define CK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
    else printf("ok  : %s\n", msg); } while (0)

static struct input_event mk(unsigned short t, unsigned short c, int v)
{
    struct input_event e; memset(&e, 0, sizeof e);
    e.type = t; e.code = c; e.value = v; return e;
}

int main(void)
{
    /* ---------- 兜底路径（无 profile）---------- */
    memset(g_match, 0, sizeof g_match);
    memset(g_key, 0, sizeof g_key);
    memset(g_ax_cal, -1, sizeof g_ax_cal);   /* 未校准：绝对轴不参与 */

    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_A, "KEY 按下置位 A"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 0); ev_apply(0, &e);
      CK(g_key[0] == 0,     "KEY 释放清位 A（旧代码卡死点）"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 2); ev_apply(0, &e);
      CK(g_key[0] == RK_A,  "KEY autorepeat(2) 视为按住"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 0); ev_apply(0, &e); }
    { struct input_event e = mk(EV_KEY, KEY_POWER, 1); ev_apply(0, &e);
      CK(g_key[0] == 0,     "非游戏 KEY 不污染键值"); }

    { struct input_event e = mk(EV_ABS, ABS_HAT0Y, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_DOWN, "hat0Y=+1 → DOWN"); }
    { struct input_event e = mk(EV_ABS, ABS_HAT0Y, 0); ev_apply(0, &e);
      CK(g_key[0] == 0,       "hat0Y=0 回中清 DOWN（旧代码卡死点）"); }
    { struct input_event e = mk(EV_ABS, ABS_HAT0X, -1); ev_apply(0, &e);
      CK(g_key[0] == RK_LEFT, "hat0X=-1 → LEFT"); }
    { struct input_event e = mk(EV_ABS, ABS_HAT0X, 1); ev_apply(0, &e);
      CK(g_key[0] == (RK_LEFT | RK_RIGHT), "hat0X=-1→+1 无中间0：LEFT 保持 + RIGHT 置位（未收到释放者不清）"); }
    { struct input_event e = mk(EV_ABS, ABS_HAT0X, 0); ev_apply(0, &e);
      CK(g_key[0] == 0,       "hat0X=0 回中清两端"); }
    /* 四方向全按再全放，必须归零（第 6 轮 0xf0 累积卡死回归项） */
    { struct input_event e;
      e = mk(EV_ABS, ABS_HAT0Y, -1); ev_apply(0, &e);
      e = mk(EV_ABS, ABS_HAT0X, -1); ev_apply(0, &e);
      CK(g_key[0] == (RK_UP | RK_LEFT), "上+左 同按");
      e = mk(EV_ABS, ABS_HAT0Y, 0);  ev_apply(0, &e);
      e = mk(EV_ABS, ABS_HAT0X, 0);  ev_apply(0, &e);
      CK(g_key[0] == 0, "全放归零（防 0xf0 累积回归）"); }

    /* ---------- profile 路径（摇杆绝对轴）----------
     * 复刻 16 号真机杀伤场景：Xbox360 摇杆 center=128，静止持续上报 128；
     * 旧代码裸 value>0 ⇒ DOWN 恒钉死。 */
    {
        static cgm_prof prof;
        memset(&prof, 0, sizeof prof);
        prof.btn[0] = prof.btn[1] = prof.btn[2] = prof.btn[3] = -1;
        prof.ax_up = -1; prof.ax_dn = 1;    /* Y 轴：负向上 / 正向下 */
        prof.ax_lf = -1; prof.ax_rt = 1;    /* X 轴：负向左 / 正向右 */
        g_match[1] = &prof;
        g_key[1] = 0;
        g_ax_cal[1][1][0] = 128; g_ax_cal[1][1][1] = 8;   /* Y: center/flat */
        g_ax_cal[1][0][0] = 128; g_ax_cal[1][0][1] = 8;   /* X: center/flat */

        { struct input_event e = mk(EV_ABS, ABS_Y, 128); ev_apply(1, &e);
          CK(g_key[1] == 0, "摇杆静止(=center 128)不产生任何方向（16 号钉死场景）"); }
        { struct input_event e = mk(EV_ABS, ABS_Y, 0); ev_apply(1, &e);
          CK(g_key[1] == RK_UP, "上推到底 → UP"); }
        { struct input_event e = mk(EV_ABS, ABS_Y, 128); ev_apply(1, &e);
          CK(g_key[1] == 0, "回中清 UP（旧代码卡死点）"); }
        { struct input_event e = mk(EV_ABS, ABS_Y, 255); ev_apply(1, &e);
          CK(g_key[1] == RK_DOWN, "下推到底 → DOWN"); }
        { struct input_event e = mk(EV_ABS, ABS_Y, 120); ev_apply(1, &e);
          CK(g_key[1] == 0, "死区内微噪 → 清 DOWN（防抖钉）"); }
        { struct input_event e = mk(EV_ABS, ABS_X, 255); ev_apply(1, &e);
          CK(g_key[1] == RK_RIGHT, "X 右推(255) → RIGHT（LEFT 未收到释放，保持？否：从未置位）"); }
        { struct input_event e = mk(EV_ABS, ABS_X, 0); ev_apply(1, &e);
          CK(g_key[1] == (RK_LEFT | RK_RIGHT) - RK_RIGHT, "X 左推(0=左到底) → LEFT（RIGHT 释放清）"); }
        { struct input_event e = mk(EV_ABS, ABS_X, 128); ev_apply(1, &e);
          CK(g_key[1] == 0, "X 回中(128) 清 LEFT（旧代码卡死点）"); }
    }

    /* ---------- profile 路径（hat 优先 + 按键码）---------- */
    {
        static cgm_prof prof2;
        memset(&prof2, 0, sizeof prof2);
        prof2.btn[0] = 6;               /* b 事件码 = 6 (BTN_SOUTH? 自定码) */
        prof2.hat_up = 1; prof2.hat_dn = 1; prof2.hat_lf = 1; prof2.hat_rt = 1;
        g_match[2] = &prof2;
        g_btn_code[2][6] = 30; g_btn_n[2] = 7;   /* profile: b 键用序号 6，序号 6 的 keycode = 30 */
        g_key[2] = 0;
        g_ax_cal[2][0][0] = -1; g_ax_cal[2][1][0] = -1;

        { struct input_event e = mk(EV_KEY, 30, 1); ev_apply(2, &e);
          CK(g_key[2] == RK_A, "profile 按键码 30 → A 置位"); }
        { struct input_event e = mk(EV_KEY, 30, 0); ev_apply(2, &e);
          CK(g_key[2] == 0,   "profile 按键码 30 释放 → 清"); }
        { struct input_event e = mk(EV_ABS, ABS_HAT0Y, 1); ev_apply(2, &e);
          CK(g_key[2] == RK_DOWN, "profile hat 路径 DOWN"); }
        { struct input_event e = mk(EV_ABS, ABS_HAT0Y, 0); ev_apply(2, &e);
          CK(g_key[2] == 0,       "profile hat 回中清"); }
    }

    /* ══════════════════════════════════════════════════════════════════
     * R517：build_btn_order 四段式枚举 —— 对齐 RetroArch udev_joypad.c
     *
     * 根因背景：内核 joydev 把 keycode 压缩成稠密序号，与原厂 joystick.zip
     *   手工表的编号语义不同；evdev 侧必须按 RetroArch 官方四段顺序枚举
     *   `input_*_btn = "N"` 的 N 才有意义：
     *     ① KEY_UP..KEY_DOWN ② BTN_MISC..KEY_MAX ③ 0..KEY_UP-1 ④ KEY_DOWN+1..BTN_MISC-1
     *   旧实现只做 ② ⇒ 设备只要在 KEY_* 区有置位，序号就整体偏移 ⇒ L/R 指向错 keycode。
     * ══════════════════════════════════════════════════════════════════ */
    {
        unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
        memset(keyb, 0, sizeof keyb);
        /* 模拟一只"既有键盘式 KEY_* 又有 BTN_*"的国产手柄：
         *   KEY_UP(103) / KEY_A(30) / BTN_SOUTH(0x130) / BTN_TL(0x136) / BTN_TR(0x137) */
        keyb[KEY_UP / LONG_BITS] |= 1UL << (KEY_UP % LONG_BITS);
        keyb[KEY_A  / LONG_BITS] |= 1UL << (KEY_A  % LONG_BITS);
        keyb[BTN_SOUTH / LONG_BITS] |= 1UL << (BTN_SOUTH % LONG_BITS);
        keyb[BTN_TL / LONG_BITS] |= 1UL << (BTN_TL % LONG_BITS);
        keyb[BTN_TR / LONG_BITS] |= 1UL << (BTN_TR % LONG_BITS);
        build_btn_order(3, keyb);
        /* 官方顺序应为：① KEY_UP → 序号0；② BTN_SOUTH → 1, BTN_TL → 2, BTN_TR → 3；
         *              ③ KEY_A → 4。（④ 空） */
        CK(g_btn_n[3] == 5,                 "四段枚举：总数 = 5");
        CK(g_btn_code[3][0] == KEY_UP,      "四段枚举：序号0 = KEY_UP（官方第①段）");
        CK(g_btn_code[3][1] == BTN_SOUTH,   "四段枚举：序号1 = BTN_SOUTH（第②段）");
        CK(g_btn_code[3][2] == BTN_TL,      "四段枚举：序号2 = BTN_TL（L 肩键）");
        CK(g_btn_code[3][3] == BTN_TR,      "四段枚举：序号3 = BTN_TR（R 肩键）");
        CK(g_btn_code[3][4] == KEY_A,       "四段枚举：序号4 = KEY_A（第③段，旧实现会漏）");

        /* 反证：旧实现（只有第②段）会得到 序号0=BTN_SOUTH，L/R 前移一位 ⇒ 错位 */
        CK(g_btn_code[3][0] != BTN_SOUTH,   "旧实现错位反证：序号0 不应是 BTN_SOUTH");
    }

    /* ══════════════════════════════════════════════════════════════════
     * R517：match_prof 同 vid:pid 多候选 + 反向子串误配
     *
     * 根因背景：controller_db.txt 里 20bc:5500 有两条（BETOP AX1 b=9 a=10 l=15 r=16 /
     *   ShanWan PS3 b=0 a=1 l=6 r=7）。旧实现按表序取第一条 ⇒ ShanWan 手柄套上
     *   BETOP 的键序 ⇒ L/R 及其它键全错。另有反向 strstr 会把 "USB Gamepad"
     *   配到任何含 "USB" 的条目。
     * ══════════════════════════════════════════════════════════════════ */
    {
        static cgm_prof pA, pB;
        cgm_prof *save = g_prof;
        int save_n = g_prof_n;
        memset(&pA, 0, sizeof pA); memset(&pB, 0, sizeof pB);
        pA.vid = 0x20bc; pA.pid = 0x5500; strcpy(pA.name, "BETOP AX1 BFM");
        pB.vid = 0x20bc; pB.pid = 0x5500; strcpy(pB.name, "ShanWan PS3/PC Wired GamePad");
        static cgm_prof tbl[2];
        tbl[0] = pA; tbl[1] = pB;
        g_prof = tbl; g_prof_n = 2;

        const cgm_prof *m1 = match_prof(0x20bc, 0x5500, "ShanWan PS3/PC Wired GamePad");
        CK(m1 == &tbl[1], "同 vid:pid 双候选：按设备名选中 ShanWan（而非表序第一条 BETOP）");
        const cgm_prof *m2 = match_prof(0x20bc, 0x5500, "BETOP AX1 BFM");
        CK(m2 == &tbl[0], "同 vid:pid 双候选：按设备名选中 BETOP");
        const cgm_prof *m3 = match_prof(0x20bc, 0x5500, "Some Unknown Pad");
        CK(m3 == NULL,    "同 vid:pid 双候选 + 名字对不上 ⇒ 不猜，返回 NULL（交兜底映射）");
        const cgm_prof *m4 = match_prof(0xdead, 0xbeef, "Some Unknown Pad");
        CK(m4 == NULL,    "无 vid:pid 命中 + 名字无交集 ⇒ NULL");
        /* 反向子串反证：设备名很短时不能倒过来匹配表名 */
        const cgm_prof *m5 = match_prof(0xdead, 0xbeef, "Pad");
        CK(m5 == NULL,    "反向子串已删：设备名 'Pad' 不得命中 'ShanWan ... GamePad'");

        g_prof = save; g_prof_n = save_n;
    }

    printf(fails ? "\n*** %d FAIL ***\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}
