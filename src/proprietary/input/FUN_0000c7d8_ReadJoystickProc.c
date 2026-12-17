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
  /* ★ R557：探针触发条件补 joy_key[1]——原条件只查 joy_key[0]!=0 ⇒
   *   slot1 的按键状态只有在 slot0 同时按下时才会被采样（360 行 K 全 b=0 实测），
   *   位域断言无法覆盖 2 号手柄。补 || 后两槽独立可观测。 */
  if (joy_key_blob._0_4_ != 0 || joy_key_blob._4_4_ != 0) cgm_probe_io('K', (unsigned)joy_key_blob._0_4_, (unsigned)joy_key_blob._4_4_);
  /* ★ R557：slot2/3 的键位域以前没有探针（K 只带 joy_key[0]/[1]）⇒ 端到端位域断言
   *   无法覆盖第 3 台手柄。补 lowercase 'k' 一行，a/b 分别 = joy_key[2]/[3]。 */
  if (joy_key_blob._8_4_ != 0 || joy_key_blob._12_4_ != 0)
    cgm_probe_io('k', (unsigned)joy_key_blob._8_4_, (unsigned)joy_key_blob._12_4_);
#endif
  joy_key_blob._8_4_ = uVar5;
  return;
}
