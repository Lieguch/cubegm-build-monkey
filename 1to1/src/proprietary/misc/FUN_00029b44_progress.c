/* ============================================================
 * progress   @ 0x00029b44   size=368B   callers=0
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

/* ★★★ R342 根修（第 29 轮真机「街机 ROM 加载停 0.00%」铁证根因）：
 *   Ghidra 把 fbalpha 进度回调的第 1 参（double 增量，走 VFP d0 寄存器）
 *   错误渲染成 `char* param_1`，并把真正的 d0 增量渲染成**未初始化局部 `double in_d0`**。
 *   后果：`progress_stepcount = in_d0 + progress_stepcount` 的浮点加法被编译器整段 DCE
 *   （我方 progress 反汇编无任何 vadd.f64），进度百分比永不增长 ⇒ 恒 0.00%。
 *
 *   【工厂铁证 · tool/factory_t1.txt `===== progress =====` 指令 6-8】
 *       6: vldr d16, [r4]        ; 读 progress_stepcount（工厂按 double 存）
 *       7: vadd.f64 d16, d0, d16 ; d0 = 第 1 参 double 增量（VFP 寄存器，非 r0）
 *       8: vstr d16, [r4]        ; 写回
 *   【权威签名 · librertro/fbalpha 上游 burn.h（本次联网取回源码逐字核对）】
 *       INT32 (__cdecl *BurnExtProgressUpdateCallback)(double dProgress, const TCHAR* pszText, bool bAbs);
 *   还原：第 1 参 = double（d0），第 2 参 = char*（r0），第 3 参 bAbs（r1）——工厂未使用。
 *   progress_stepcount 仍是 8 字节全局（工厂按 double 位存储），此处用 union 位重解释累加，
 *   不改 auto-generate 的类型系统（globals.h 的 undefined8 与 factory_image.S 的 .size 0x8 保持不动）。
 */
void progress(double dProgress,char *pszText)

{
  char acStack_120 [260];
  union { double d; gh_u8 u; } step;
  
  step.u = progress_stepcount;       /* 读回当前（double 的 8 字节位模式） */
  step.d = step.d + dProgress;       /* 累加增量 = 工厂 vadd.f64 */
  progress_stepcount = step.u;       /* 写回 */
  if (*pszText == '\0') {
    RARCH_LOG("    %2.2f%%\n",dProgress,SUB84(step.u,0),(gh_u4)(step.u>>0x20));
    sprintf(acStack_120,"    %2.2f%%",(gh_u4)step.u,(gh_u4)(step.u>>0x20));
  }
  else if (dProgress == 0.0) {
    RARCH_LOG("00 Loading %s\n",pszText);
    sprintf(acStack_120,"Loading %s        ",pszText);
  }
  else {
    RARCH_LOG("01 %s: %2.2f%%\n",pszText,SUB84(step.u,0),(gh_u4)(step.u>>0x20));
    sprintf(acStack_120,"Loading: %2.2f%%",(gh_u4)step.u,(gh_u4)(step.u>>0x20));
  }
  OutRect._16_4_ = 0x500;
  OutRect._20_4_ = 0x2d0;
  OutRect._8_4_ = 0;
  OutRect._12_4_ = 0;
  memset((void *)(scr_h_size * (scr_v_size + -0x30) + DAT_003af29c),0,scr_h_size * 0xc0);
  mui_outputxy_t(DAT_003af29c,scr_h_size / 3,scr_v_size / 2,0x28,0xffff,acStack_120);
  ForceFlashCount = 0;
  dispFlip(DAT_003af29c,DAT_003af2a0,DAT_003af2a4,DAT_003af2a0 << 1);
  return;
}
