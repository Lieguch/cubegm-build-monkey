#!/usr/bin/env python3
# R586 patch（61号真机根因）：
# A. 键码映射改官方 RetroArch 序号位置语义（btn_code[pos]）：
#    - 不再因"设备 keycode 不在 BTN_SOUTH 命名空间"而丢弃已命中的 profile（61号 0810:0001
#      官方 profile Twin USB Joystick 被 R574 的 btn_codes_aligned 判错位丢弃 → 全灭）。
#    - build_keycode_map：
#        ① pr != NULL：按 profile 序号位置建表（slot -> pos -> btn_code[pos] -> RK 位）
#        ② pr == NULL：先做标准 keycode 直映（与历史行为一致，门禁兼容）
#        ③ 位置兜底补空：对仍未被映射的按键，按默认槽位顺序补（覆盖 BTN_0../BTN_JOYSTICK 区命名空间）
#        ④ 直映补空：标准 keycode（BTN_SOUTH.. / BTN_DPAD_*）只在未被占用时才写入，绝不覆盖位置映射
#    - keycode_rk：rk_by_keycode 命中优先（含位置映射），map_fallback_key 二级兜底不变。
#    - 摇杆方向兜底（key_stick）：仅当 profile 未声明 hat 方向与 ax 方向时启用（避免与 profile 方向源叠加出组合位）。
# B. 菜单输入（FUN_0000c8f0_ReadJoystick.c）：P1 无按键时回退读 P2（主菜单只读 joy_key[0]，P2 手柄在菜单全无效），
#    P1 有输入时 P1 绝对优先（单值，不产生跨手柄组合位）；游戏主循环读 joy_key blob 不受影响。
#    加菜单层探针 'N'（b=去抖后放行值，a=输入源值）变化即报，下轮直接定位菜单层断点。
import os

P = 'src/upgrade/evdev_gamepad.c'
s = open(P, encoding='utf-8', newline='').read().replace('\r\n', '\n')
def rep(old, new, cnt=1):
    global s
    n = s.count(old)
    assert n == cnt, f"count={n} for {old[:80]!r}"
    s = s.replace(old, new, cnt)

# ---- 1. 槽位 -> RK 位 表 + 序号映射 helper ----
rep("/* 键码 -> RK 位（两路同一函数：事件流 EV_KEY 与 pad_sync 的 EVIOCGKEY 当前态共用） */",
"""/* profile 槽位序号（key_slot 口径：0 b,1 a,2 y,3 x,4 l,5 r,6 l2,7 r2,8 l3,9 r3,10 sel,11 st）-> RK 位。
 * 与测试装置 keymap 及文件头注释逐位一致（y 槽=0x1000，x 槽=0x8000）。l3/r3 rkgame 无对应位。 */
static const unsigned int slot_rk[12] = {
    0x2000u, 0x4000u, 0x1000u, 0x8000u, 0x0400u, 0x0800u,
    0x0100u, 0x0200u, 0x0000u, 0x0000u, 0x0001u, 0x0008u
};

/* 键码 -> RK 位（两路同一函数：事件流 EV_KEY 与 pad_sync 的 EVIOCGKEY 当前态共用） */""")

# ---- 2. build_keycode_map 重写 ----
bk_s = s.index("static void build_keycode_map(slot_t *s, const cgm_prof *pr)\n{")
bk_e = s.index("static void slot_calibrate(int slot)\n{")
s = s[:bk_s] + """static int code_already_in_map(const slot_t *s, int code)
{
    return (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0])
            && s->rk_by_keycode[code] != 0);
}

static void map_at(slot_t *s, int code, unsigned int rk)
{
    if (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]) && rk)
        s->rk_by_keycode[code] = rk;
}

static void build_keycode_map(slot_t *s, const cgm_prof *pr)
{
    int i;
    memset(s->rk_by_keycode, 0, sizeof s->rk_by_keycode);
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
            /* 位置已被其它槽占用时不重复写（保留先者）；直接写目标 keycode */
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
        /* 无 profile：标准 keycode 直映（与历史兜底一致，标准命名空间设备行为不变） */
        s->rk_by_keycode[BTN_SOUTH] = RK_A;
        s->rk_by_keycode[BTN_EAST]  = RK_B;
        s->rk_by_keycode[BTN_NORTH] = RK_X;
        s->rk_by_keycode[BTN_WEST]  = RK_Y;
        s->rk_by_keycode[BTN_TL]    = RK_TL1;
        s->rk_by_keycode[BTN_TR]    = RK_TR1;
        s->rk_by_keycode[BTN_TL2]   = RK_TL2;
        s->rk_by_keycode[BTN_TR2]   = RK_TR2;
        s->rk_by_keycode[BTN_SELECT]= RK_SELECT;
        s->rk_by_keycode[BTN_START] = RK_START;
    }
    /* 位置兜底补空：仍未映射的按键（如 BTN_0../BTN_JOYSTICK 命名空间且无 profile 的键）按槽位顺序补位。
     * 槽位顺序与标准手柄一致：b,a,y,x,l,r,l2,r2,sel,st；已被标准 keycode 占用的槽位跳过。 */
    {
        static const int default_slots[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 10, 11 };
        int occupied[12] = { 0 };
        for (int k = 0; k < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]); k++) {
            unsigned int rk = s->rk_by_keycode[k];
            for (int sl = 0; sl < 12; sl++) if (slot_rk[sl] && slot_rk[sl] == rk) occupied[sl] = 1;
        }
        int di = 0;
        for (int p = 0; p < s->btn_n; p++) {
            int code = s->btn_code[p];
            if (code_already_in_map(s, code)) continue;   /* 已有位置/直映映射 */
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
            if (!code_already_in_map(s, fill[u].code)) map_at(s, fill[u].code, fill[u].rk);
    }
    {
        int n = 0;
        for (i = 0; i < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]); i++)
            if (s->rk_by_keycode[i]) n++;
        /* a=0x12 保留 n，bit16 表示 BTN_TR 有映射（供门禁/人工核对） */
        CGM_EV_TRACE(0x12u, (unsigned)(n | (s->rk_by_keycode[BTN_TR] ? 0x10000u : 0)));
    }
}

""" + s[bk_e:]

# ---- 3. slot_calibrate：不再因 keycode 命名空间丢弃 profile；保留 aligned 作观测 ----
rep("""    if (pr && btn_have && keycode_ok && (!hat_need || hat_have) && (!ax_need || ax_have)) {
        s->aligned = 2;
    } else if (pr && btn_have && keycode_ok) {
        s->aligned = 1;
    } else {
        /* R574：profile 的按键序号与设备实际 keycode 不符 ⇒ 该 profile 对该设备错位，
         * 不套用 profile 映射，改走按实际 keycode 的兜底映射（避免 L1→L2 类错位）。 */
        s->aligned = 0;
        pr = NULL;
    }""", """    /* ★ R586：profile 命中即采用（序号位置映射本身不依赖 keycode 命名空间）。
     *   aligned 仅作观测记录：2=能力齐全且 keycode 序也吻合，1=可用，0=keycode 命名空间不符
     *   但序号位置映射仍按官方语义生效（61号 0810:0001 Twin USB Joystick 即此）。 */
    if (pr && btn_have && keycode_ok && (!hat_need || hat_have) && (!ax_need || ax_have))
        s->aligned = 2;
    else if (pr && btn_have)
        s->aligned = 1;
    else
        s->aligned = 0;""")

# ---- 4. 摇杆兜底仅在 profile 未声明方向源时启用（避免多源叠加出组合位） ----
rep("""        if (ev->code == ABS_X || ev->code == ABS_Y) {
            /* 各方向来源组互不覆盖（key_stick 独立组，最终取并集），故摇杆方向兜底
             * 不因 profile 声明 hat 而让位；摇杆自身回中只清自己组内的位。 */
            if (1) {""", """        if (ev->code == ABS_X || ev->code == ABS_Y) {
            /* ★ R586：profile 已声明方向源（hat 或方向轴）时，方向由 profile 路径管，
             *   不再叠加 key_stick（菜单用 == 单值判断，多源叠加会产生组合位使菜单失灵）。
             *   无 profile（或 profile 无方向声明）时才启用摇杆方向兜底。 */
            int prof_has_dir = (p != NULL) && (p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt
                                              || p->ax_up || p->ax_dn || p->ax_lf || p->ax_rt);
            if (!prof_has_dir) {""")

# build 标识改为 0x586
rep("    CGM_EV_TRACE(0x1e01u, 0x585u);   /* R585 构建标识：真机 trace 机械核对 */",
    "    CGM_EV_TRACE(0x1e01u, 0x586u);   /* R586 构建标识：真机 trace 机械核对 */")

open(P + '.tmp', 'w', encoding='utf-8', newline='\n').write(s)
os.replace(P + '.tmp', P)

# ================= B. ReadJoystick 菜单输入回退 =================
P2 = 'src/proprietary/input/FUN_0000c8f0_ReadJoystick.c'
t = open(P2, encoding='utf-8', newline='').read().replace('\r\n', '\n')
old_body = t[t.index('  if ((joy_key_blob._0_4_ != joytemp0)'):]
new_body = """  /* ★ R586（61号真机「1拖1 手没反应」根因）：主菜单（mui_ReadJoystick -> 本函数）
   *   只读取 P1（joy_key_blob._0_4_）；当两台手柄落在 P1/P2 而用户手里的手柄在 P2 时，
   *   菜单里怎么按都无效（61号 045e 落 slot1，K b 有 A/X/L1/L2/方向而菜单读 K a）。
   *   机制级修正：菜单输入源在「P1 当前无按键」时回退取 P2；P1 有输入时 P1 绝对优先
   *   （单值选择，不合并、不产生跨手柄组合位）。游戏主循环直接读 joy_key blob 的
   *   P1/P2 分量，不经过本函数 ⇒ 双人游戏通道完全不受影响。 */
  {
    gh_uint menu_src = joy_key_blob._0_4_;
    if (menu_src == 0) menu_src = joy_key_blob._4_4_;
    if ((menu_src != joytemp0) || (joy_key_blob._4_4_ != joytemp1)) {
      joytemp0 = menu_src;
      joytemp1 = joy_key_blob._4_4_;
    }
    if (menu_src != 0) {
      if (menu_src != Joy1_Press) {
        Joy1_Press = menu_src;
        Joy1_Delay = 0;
        return RJ_MENU_RET(menu_src);
      }
      Joy1_Delay = Joy1_Delay + 1;
      if (Joy1_Delay < 0x27) {
        uVar1 = 0;
      }
      else {
        Joy1_Delay = 0x1e;
        uVar1 = menu_src;
      }
      return RJ_MENU_RET(uVar1);
    }
    Joy1_Delay = 0;
    Joy1_Press = 0;
    return RJ_MENU_RET(0u);
  }
}
#ifdef CGM_DIAG_TRACE_INPUT
#undef RJ_MENU_RET
#endif
"""
t = t[:t.index('  if ((joy_key_blob._0_4_ != joytemp0)')] + new_body
if 'extern void cgm_probe_io' not in t:
    t = t.replace('#ifdef CGM_DIAG_TRACE_INPUT\nextern void cgm_probe_tick(void);',
                  '#ifdef CGM_DIAG_TRACE_INPUT\nextern void cgm_probe_tick(void);\nextern void cgm_probe_io(int tag, unsigned a, unsigned b);', 1)
open(P2 + '.tmp', 'w', encoding='utf-8', newline='\n').write(t)
os.replace(P2 + '.tmp', P2)
print("R586 patched")
