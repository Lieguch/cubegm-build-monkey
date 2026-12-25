/* ============================================================
 * ReadJoystickProc   @ 0x0000c7d8   size=96B   callers=5
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);
#endif

void ReadJoystickProc(void)

{
  gh_uint uVar1;
  gh_uint uVar2;
  gh_uint uVar3;
  gh_uint uVar4;
  gh_u4 uVar5;
  
  uVar2 = RF_joy_key_blob._4_4_;
  uVar1 = (gh_uint)RF_joy_key;
  uVar3 = ReadUSBJoy(0);
  uVar4 = ReadUSBJoy(1);
  uVar5 = ReadUSBJoy(2);
  joy_key_blob._12_4_ = ReadUSBJoy(3);
  joy_key_blob._0_4_ = uVar1 | uVar3;
  joy_key_blob._4_4_ = uVar2 | uVar4;
#ifdef CGM_DIAG_TRACE_INPUT
  /* ★ R561e（CI 实测 4/18 MISS 的根因）：旧探针只在**非零**时发射 ⇒
   *   "首次按下前"没有 0 态行（rise=False）、"最后释放后"也没有 0 态行（fall=False）。
   *   （CI 日志 slot0 序列 0x2000→0x4000→…→0x0，确实缺 0 行 ⇒ 位域断言 4 MISS 是
   *   **探针观测缺口**，不是产品问题。）
   *   修法：**值变化即发射**（含归零），首帧必发一行 0 态基线。  */
  {
    static gh_uint s_k0, s_k1;
    static gh_u4   s_k2, s_k3;
    static int     s_kinit;
    gh_uint k0 = (gh_uint)joy_key_blob._0_4_;
    gh_uint k1 = (gh_uint)joy_key_blob._4_4_;
    gh_u4   k2 = joy_key_blob._8_4_;
    gh_u4   k3 = joy_key_blob._12_4_;
    if (!s_kinit || k0 != s_k0 || k1 != s_k1 || k2 != s_k2 || k3 != s_k3) {
      cgm_probe_io('K', (unsigned)k0, (unsigned)k1);
      cgm_probe_io('J', 0x300u, (unsigned)uVar4);   /* R585：uVar4=ReadUSBJoy(1) 直接值 */
      cgm_probe_io('k', (unsigned)k2, (unsigned)k3);
      s_k0 = k0; s_k1 = k1; s_k2 = k2; s_k3 = k3; s_kinit = 1;
    }
  }
#endif
  joy_key_blob._8_4_ = uVar5;
  return;
}
