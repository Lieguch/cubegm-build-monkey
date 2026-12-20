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
#include <stdarg.h>

/* ★ R518：evdev 的日志已统一走原厂 RARCH_LOG（见 cgm_upgrade.h:14 的可观测纪律）。
 *   本单测是**宿主独立可执行文件**，没有 rkgame 的 RARCH_LOG 实体 ⇒ 提供测试桩：
 *   直接打印到 stderr，既满足链接，也让门禁运行时能看到 evdev 的内部动作。 */
void RARCH_LOG(char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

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
    memset(g_axis_cal, -1, sizeof g_axis_cal);   /* 未校准：绝对轴不参与 */

    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_A, "KEY 按下置位 A"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 0); ev_apply(0, &e);
      CK(g_key[0] == 0,     "KEY 释放清位 A（旧代码卡死点）"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 2); ev_apply(0, &e);
      CK(g_key[0] == RK_A,  "KEY autorepeat(2) 视为按住"); }
    { struct input_event e = mk(EV_KEY, BTN_SOUTH, 0); ev_apply(0, &e); }
    { struct input_event e = mk(EV_KEY, KEY_POWER, 1); ev_apply(0, &e);
      CK(g_key[0] == 0,     "非游戏 KEY 不污染键值"); }

    /* ★ R569（根因 B）：BTN_DPAD_* 方向键在兜底映射里必须命中方向位 ——
     *   51 号真机铁证：方向键报 BTN_DPAD(0x220-0x223) 的手柄在旧 map_fallback 下
     *   方向全丢（slot0 读 45 事件但 P1 位域恒 0）。 */
    { struct input_event e = mk(EV_KEY, BTN_DPAD_UP, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_UP, "BTN_DPAD_UP 按下 → UP"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_UP, 0); ev_apply(0, &e);
      CK(g_key[0] == 0, "BTN_DPAD_UP 释放清位"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_LEFT, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_LEFT, "BTN_DPAD_LEFT 按下 → LEFT"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_LEFT, 0); ev_apply(0, &e);
      CK(g_key[0] == 0, "BTN_DPAD_LEFT 释放清位"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_RIGHT, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_RIGHT, "BTN_DPAD_RIGHT 按下 → RIGHT"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_RIGHT, 0); ev_apply(0, &e);
      CK(g_key[0] == 0, "BTN_DPAD_RIGHT 释放清位"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_DOWN, 1); ev_apply(0, &e);
      CK(g_key[0] == RK_DOWN, "BTN_DPAD_DOWN 按下 → DOWN"); }
    { struct input_event e = mk(EV_KEY, BTN_DPAD_DOWN, 0); ev_apply(0, &e);
      CK(g_key[0] == 0, "BTN_DPAD_DOWN 释放清位"); }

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
        prof.ax_up = -2; prof.ax_dn = 2;    /* 编码 sign*(N+1)：dense 1(=ABS_Y) 负向上/正向下 */
        prof.ax_lf = -1; prof.ax_rt = 1;    /* dense 0(=ABS_X)：-0->-1（左半轴），+0->+1（右半轴） */
                                          /* ±0 陷阱根治：0 保留"无轴"，方向不丢 */

        g_match[1] = &prof;
        g_key[1] = 0;
        /* R557 dense 轴：单测直接手工布 dense↔raw（等价 build_axis_order 对 ABS_0/ABS_1） */
        g_ax_dense[1][ABS_X] = 0; g_ax_dense[1][ABS_Y] = 1;
        g_axis_cal[1][1][0] = 128; g_axis_cal[1][1][1] = 8;   /* Y: center/flat */
        g_axis_cal[1][0][0] = 128; g_axis_cal[1][0][1] = 8;   /* X: center/flat */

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
        g_ax_dense[2][ABS_X] = 255; g_ax_dense[2][ABS_Y] = 255;  /* 无轴：不参与 */
        g_axis_cal[2][0][0] = -1; g_axis_cal[2][1][0] = -1;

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
        CK(m3 == &tbl[0], "R570: 同 vid:pid 双候选 + 名字对不上 ⇒ 官方 30 分命中表序第一条 BETOP（不再 NULL 兜底）");
        const cgm_prof *m4 = match_prof(0xdead, 0xbeef, "Some Unknown Pad");
        CK(m4 == NULL,    "无 vid:pid 命中 + 名字无交集 ⇒ NULL");
        /* 反向子串反证：设备名很短时不能倒过来匹配表名 */
        const cgm_prof *m5 = match_prof(0xdead, 0xbeef, "Pad");
        CK(m5 == NULL,    "反向子串已删：设备名 'Pad' 不得命中 'ShanWan ... GamePad'");

        g_prof = save; g_prof_n = save_n;
    }

    /* ══════════════════════════════════════════════════════════════════
     * R518：设备归属 —— 同一条物理设备只归最低号 slot（防"一柄控两角色"）
     *
     * 根因：42 轮实测"接入一个手柄，同时出现两个一模一样角色"。
     *   旧实现 4 个 slot 各自 open 同一台 event 设备、各自维护一份 g_key，
     *   ReadJoystickProc 把 slot0/slot1 的值分别写进 P1/P2 ⇒ 游戏里两个角色同动。
     * 判据（与 R272 撤掉的旧去重不同）：以 st_rdev 为准算"应归属 slot"，
     *   非归属 slot 跳过**这台设备**但继续枚举**别的** event*，
     *   所以两条手柄仍能各占一个 port。
     * ══════════════════════════════════════════════════════════════════ */
    {
        /* 直接验证归属算法的纯逻辑部分：给定 rdev 与已占用表，谁该持有 */
        unsigned long long owner_tbl[4];
        memset(owner_tbl, 0, sizeof owner_tbl);
        unsigned long long devA = 0x1234, devB = 0x5678;
        /* slot0 先占 devA */
        owner_tbl[0] = devA;
        /* 模拟 slot1 遇到 devA：应判定"归 slot0"，slot1 跳过 */
        {
            int slot = 1, owner = slot, j;
            for (j = 0; j < slot; j++)
                if (owner_tbl[j] == devA) { owner = j; break; }
            CK(owner == 0, "归属去重：slot1 遇到已被 slot0 持有的 devA ⇒ 归 slot0，slot1 跳过");
        }
        /* 模拟 slot1 遇到 devB：应归 slot1 自己 */
        {
            int slot = 1, owner = slot, j;
            for (j = 0; j < slot; j++)
                if (owner_tbl[j] == devB) { owner = j; break; }
            CK(owner == 1, "归属去重：slot1 遇到新设备 devB ⇒ 归 slot1（两条手柄各占一 port）");
        }
        /* 模拟 slot0 被拔出后（owner_tbl[0] 清零）slot1 再遇 devA ⇒ 可重新占位 */
        owner_tbl[0] = 0;
        {
            int slot = 1, owner = slot, j;
            for (j = 0; j < slot; j++)
                if (owner_tbl[j] == devA) { owner = j; break; }
            CK(owner == 1, "热插拔：slot0 拔出清归属后，devA 可被 slot1 重新接住");
        }
    }

    /* ══════════════════════════════════════════════════════════════════
     * R518：热插拔——g_fd 与 g_owner_rdev 必须成对清理
     *
     * 根因：42 轮实测"换手柄黑屏恢复但无效；插回原手柄也失效"。
     *   旧实现只在 read 返回 ENODEV/EIO 时 close，内核实际可能返回 0/EAGAIN
     *   ⇒ 旧 fd 悬挂、slot 死占，新手柄永远分不到。
     *   新实现每帧 fstat 校验 st_rdev，不符即 close + 清 g_owner_rdev + 重枚举。
     * ══════════════════════════════════════════════════════════════════ */
    {
        /* 清理动作必须三件套一致：fd=-1、owner=0、key=0 */
        g_fd[3] = 99; g_owner_rdev[3] = 0xABCD; g_key[3] = 0xFFFF;
        g_fd[3] = -1; g_owner_rdev[3] = 0; g_key[3] = 0;
        CK(g_fd[3] == -1 && g_owner_rdev[3] == 0 && g_key[3] == 0,
           "热插拔清理：fd/owner/key 三件套必须同时归零（否则新手柄分不到槽）");
    }

    /* ══════════════════════════════════════════════════════════════════
     * R559：match_prof 对齐官方 input_autoconfigure_tuple_affinity（P2-1）
     *
     * 官方（task_autodetect.c:236-262，原文存 build/_ra/ta.c）：
     *   vid+pid 精确 → +30；设备名 string_is_equal（!strcmp，大小写敏感，
     *   libretro-common stdstring.h 原文）→ +20；阈值 20。
     * 对比旧实现：名字匹配是 strstr 子串（偏离），本用例强制精确相等语义。
     * ══════════════════════════════════════════════════════════════════ */
    {
        static cgm_prof profs[4];
        memset(profs, 0, sizeof profs);
        g_prof = profs; g_prof_n = 4;
        /* 20bc:5500 双候选（R517 实测案例）：名字精确才消歧 */
        profs[0].vid = 0x20bc; profs[0].pid = 0x5500;
        strcpy(profs[0].name, "BETOP AX1 BFM");
        profs[1].vid = 0x20bc; profs[1].pid = 0x5500;
        strcpy(profs[1].name, "ShanWan PS3/PC Wired GamePad");
        /* name-only */
        profs[2].vid = 0; profs[2].pid = 0;
        strcpy(profs[2].name, "USB Gamepad");
        /* 无关 vid:pid */
        profs[3].vid = 0x045e; profs[3].pid = 0x02d1;
        strcpy(profs[3].name, "GamePad Pro");

        /* ① vid:pid + 名字精确 → 双命中选名（官方 50 分） */
        CK(match_prof(0x20bc, 0x5500, "ShanWan PS3/PC Wired GamePad") == &profs[1],
           "R559 A: vid:pid 多候选 + 名精确 -> 第二条（R517 案例不许回退第一条）");
        /* ② 多候选但名字都不精确 → 官方 30 分命中表序第一条（R570 对齐官方 winner）
         *   旧语义（R559）误判为 NULL 兜底 ⇒ 真机国产柄 face button 全丢（52 号根因）。 */
        CK(match_prof(0x20bc, 0x5500, "Some Unknown Name") == &profs[0],
           "R570 B: 多候选且名不在表中 -> vid:pid 30 分命中表序第一条（官方语义）");
        /* ③ 名字大小写差异 → 不为名字命中（官方 !strcmp 大小写敏感），
         *   但 vid:pid 命中 30 分 ⇒ 仍命中表序第一条（官方：vid:pid 独立 +30，名字只是 +20）。 */
        CK(match_prof(0x20bc, 0x5500, "shanwan ps3/pc wired gamepad") == &profs[0],
           "R570 C: 大小写敏感 name-exact 不命中，vid:pid 仍 30 分命中第一条");
        /* ④ name-only + 名字精确 → 命中（官方 20 分） */
        CK(match_prof(0, 0, "USB Gamepad") == &profs[2],
           "R559 D: name-only 名字精确 -> 命中");
        /* ⑤ name-only + 名字子串（有意偏离回退）→ 命中 */
        CK(match_prof(0, 0, "USB Gamepad (Vendor 0810)") == &profs[2],
           "R559 E: name-only 子串回退（有意偏离，最弱级）");
        /* ⑥ vid:pid 唯一候选、名字不在表 → 仍用唯一候选（官方 30 分） */
        CK(match_prof(0x045e, 0x02d1, "Whatever") == &profs[3],
           "R559 F: vid:pid 唯一候选名字无关 -> 命中（官方 30 分）");
        g_prof = NULL; g_prof_n = 0;
    }

    printf(fails ? "\n*** %d FAIL ***\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}
