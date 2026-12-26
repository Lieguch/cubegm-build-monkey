/* ============================================================
 * mui_DisplayThumbnailThread   @ 0x0001972c   size=292B   callers=0
 * module: 02_mui_menu_ui
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

void mui_DisplayThumbnailThread(void)

{
  gh_uint uVar1;
  int iVar2;
  int iVar3;
  pthread_t __th;
  gh_uint uVar4;
  gh_uint unaff_r4;
  int iVar5;
  
  iVar2 = GetTicks();
  if ((DisplayThumbnailflag & 1) != 0) {
    iVar5 = 0;
    do {
      if ((DisplayThumbnailflag & 2) == 0) {
        unaff_r4 = unaff_r4 + 1;
      }
      else {
        uVar4 = DisplayThumbnailflag | 8;
        if ((DisplayThumbnailflag & 4) == 0) {
          unaff_r4 = 1;
          DAT_003af280 = 0;
          /* ★ R554 根治（QEMU 复现47号）：原 `flag = flag | 0xc` 是非原子读-改-写，
           *   主线程 mui_menu.c:174 `flag &= 0xfe` 清 bit0 后会被线程用旧值把 bit0 写回(0x7)
           *   ⇒ 主线程 while(flag!=0) 永久死等、线程 while(flag&1) 永不退出。
           *   改原子 fetch_or：只对最新值置位，不会恢复已被清除的 bit0。 */
          __atomic_fetch_or(&DisplayThumbnailflag, 0xcu, __ATOMIC_SEQ_CST);
        }
        else {
          uVar1 = unaff_r4 & 0x3f;
          unaff_r4 = unaff_r4 + 1;
          /* R554：原 `DisplayThumbnailflag = uVar4`(flag|8 旧值快照) 同样会写回 bit0 → 原子 fetch_or */
          __atomic_fetch_or(&DisplayThumbnailflag, 8u, __ATOMIC_SEQ_CST);
          if (uVar1 != 0) goto LAB_0001977c;
        }
#ifdef CGM_DIAG_TRACE_INPUT
        extern void cgm_probe_io(int tag, unsigned a, unsigned b);
        { int t0 = GetTicks(); mui_DisplayThumbnail(); int dt = GetTicks() - t0;
          if (dt > 50) cgm_probe_io('T', 0x0ff0u, (unsigned)dt); }
#else
        mui_DisplayThumbnail();
#endif
        DAT_003af274 = DAT_003af274 | 1;
      }
LAB_0001977c:
      /* R554：原 `flag &= 0xf7` 非原子 RMW（读旧值后写回也会覆盖 bit0）→ 原子 fetch_and */
      __atomic_fetch_and(&DisplayThumbnailflag, ~8u, __ATOMIC_SEQ_CST);
      iVar3 = GetTicks();
      iVar3 = (iVar5 / 0x3c + iVar2) - iVar3;
      if (0 < iVar3) {
        usleep(iVar3 * 1000);
      }
      iVar5 = iVar5 + 1000;
    } while ((DisplayThumbnailflag & 1) != 0);
  }
  __th = pthread_self();
  pthread_detach(__th);
  DisplayThumbnailflag = 0;
  return;
}
