/* ============================================================
 * ReadJoystick   @ 0x0000c8f0   size=204B   callers=2
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_tick(void);
extern void cgm_probe_io(int tag, unsigned a, unsigned b);
#endif

gh_u4 ReadJoystick(void)

{
#ifdef CGM_DIAG_TRACE_INPUT
  cgm_probe_tick();   /* ★ R266：UI 主循环心跳（卡死判定的唯一基准） */
#endif
  gh_u4 uVar1;
#ifdef CGM_DIAG_TRACE_INPUT
#define RJ_MENU_RET(v) (({ unsigned rj_v = (unsigned)(v); static unsigned s_last_v; if (s_last_v != rj_v) { s_last_v = rj_v; cgm_probe_io('N', rj_v, (unsigned)Joy1_Delay); } rj_v; }))
#else
#define RJ_MENU_RET(v) (v)
#endif
  
  /* ★ R256：SRAM 每帧 poll 已挪到 Load_Proc2 游戏主循环。原挂在此 ReadJoystick()，
   *   但游戏主循环走 ReadJoystickProc() 不经过本函数 ⇒ poll 是死代码、断电保护从未生效。 */
  ReadJoystickProc();
#ifdef CGM_DIAG_JOY
  /* 诊断（交付不含）：打印防抖状态机输入，判定"放行值为何恒 0" */
  if (joy_key_blob._0_4_ != 0 || Joy1_Press != 0) {
    fprintf(stderr, "[diagjoy2] blob=0x%08x press=0x%08x delay=%d\n",
            (unsigned)joy_key_blob._0_4_, (unsigned)Joy1_Press, (int)Joy1_Delay);
  }
#endif
  /* ★ R586（61号真机「1拖1 手没反应」根因）：主菜单（mui_ReadJoystick -> 本函数）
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
