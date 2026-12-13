/* ============================================================
 * Load_Proc2   @ 0x002b5c08   size=1256B   callers=12
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);  /* R511：每帧输入状态铁证探针 */
#endif
#ifdef CGM_ENABLE_SRAM
#include "cgm_upgrade.h"   /* 目的 2：SRAM 电池存档（每帧 poll + 首帧读回） */
#endif

void Load_Proc2(void)

{
  gh_uint uVar1;
  gh_bool bVar2;
  void *uVar3;
  gh_code *pcVar4;
  int iVar5;
  int iVar6;
  int iVar7;
  gh_uint uVar8;
  int local_50;
  
  _retro_get_region = (gh_code *)dlsym(handle_emurun,"retro_get_region");
  if (_retro_get_region == (gh_code *)0x0) {
    RARCH_LOG("find retro_get_region process fail \n");
    return;
  }
  pal_ntsc = (*_retro_get_region)();
  RARCH_LOG("pal_ntsc:%d\n",pal_ntsc);
  uVar3 = handle_emurun;
  _retro_run = (gh_code *)dlsym(handle_emurun,"retro_run");
  _SetFrameSkip = (gh_code *)dlsym(uVar3,"SetFrameSkip");
  if (_SetFrameSkip != (gh_code *)0x0) {
    RARCH_LOG("find _SetFrameSkip process\n");
  }
  if (pal_ntsc == 0) {
    sound_len = 0xb7c;
  }
  else {
    sound_len = 0xdc8;
  }
  RetroInitSound();
  bVar2 = true;
  gettimeofday((timeval *)&outTimeVal,(__timezone_ptr_t)0x0);
  inTimeVal_blob._0_4_ = (int)outTimeVal;
  inTimeVal_blob._4_4_ = outTimeVal_blob._4_4_;
  diff_prev_global = 0;
  local_50 = 0;
  initialTicks = (int)outTimeVal * 1000 + outTimeVal_blob._4_4_ / 1000;
  if (pal_ntsc == 0) {
    fps = 0x3c;
  }
  else {
    fps = 0x32;
  }
  maxSkips = 2;
#ifdef CGM_ENABLE_SRAM
  /* ★ R331：读回提前到「首帧 retro_run 之前」——MD 游戏在启动早期检测 SRAM
   *   决定主菜单 CONTINUE 与否，首帧后才写（LoadDefaultState）= 太晚。
   *   cgm_sram_load 已支持 size==0（全零检测）时用 .srm 文件长度兜底读回。 */
  (void)cgm_sram_load_base();
#endif
  FrameCount0 = 0;
  skipCounter = 0;
  FrameCount = 0;
  do {
    if (joy_key_blob._0_4_ == GameMenuHotKey) {
      iVar6 = PauseMenu();
      if (iVar6 != 0) {
LAB_002b60a4:
#ifdef CGM_ENABLE_SRAM
      /* ★ R331：退出落盘——SaveDefaultState 仅热键触发（Load_Proc2:91），退出路径
       *   原本不落盘，存档后 5s 内退出必丢（poll 5s 节流窗口）。必须在
       *   retro_unload_game/retro_deinit/dlclose 之前无条件 flush（SRAM 视图还活着）。 */
      (void)cgm_sram_flush_base();
#endif
      run_process("retro_unload_game",0);
        run_process("retro_deinit",0);
        dlclose(handle_emurun);
#ifdef CGM_ENABLE_SRAM
        /* ★ R333：dlclose 后立即清 g_gd/g_gs，否则下个 poll/CGM_KS 周期调
         *   cgm_refresh → g_gs(野指针) → SIGSEGV（25 轮崩溃根因）。 */
        cgm_sram_unbind();
        cgm_sram_set_base(NULL);   /* 顺带清 base，避免旧路径残留被复用 */
#endif
        return;
      }
      gettimeofday((timeval *)&outTimeVal,(__timezone_ptr_t)0x0);
      inTimeVal_blob._0_4_ = (int)outTimeVal;
      inTimeVal_blob._4_4_ = outTimeVal_blob._4_4_;
      diff_prev_global = 0;
      FrameCount0 = 0;
      skipCounter = 0;
      FrameCount = 0;
      initialTicks = (int)outTimeVal * 1000 + outTimeVal_blob._4_4_ / 1000;
      maxSkips = 2;
      if (pal_ntsc == 0) {
        fps = 0x3c;
      }
      else {
        fps = 0x32;
      }
    }
    else if ((int)(joy_key_blob._0_4_) < 0) goto LAB_002b60a4;
    if (SaveDefaultStateKey == joy_key_blob._0_4_) {
      if (local_50 == 0) {
        SaveDefaultState();
        local_50 = 0xf;
      }
    }
    else if (local_50 != 0) {
      local_50 = local_50 + -1;
    }
    gettimeofday((timeval *)&outTimeVal,(__timezone_ptr_t)0x0);
    iVar6 = initialTicks;
    iVar7 = (int)outTimeVal * 1000 + outTimeVal_blob._4_4_ / 1000;
    FrameCount0 = FrameCount0 + 1;
    uVar1 = (gh_uint)(fps * (iVar7 - initialTicks)) / 1000;
    if (uVar1 < FrameCount0) {
      iVar5 = __aeabi_uidiv(FrameCount0 * 1000 + -1000,fps);
      iVar6 = (iVar5 - iVar7) + iVar6;
      if (0 < iVar6) {
        usleep(iVar6 * 1000);
      }
LAB_002b5f64:
      FrameSkip = (gh_uint)(0 < skipCounter);
      uVar8 = (gh_uint)(0 >= skipCounter);
    }
    else {
      if ((uVar1 != FrameCount0) && (skipCounter < maxSkips)) {
        skipCounter = skipCounter + 1;
        goto LAB_002b5f64;
      }
      uVar8 = 1;
      FrameSkip = 0;
      skipCounter = 0;
      FrameCount0 = uVar1;
    }
    pcVar4 = _SetFrameSkip;
    iVar6 = fps_ptr + 1;
    *(gh_uint *)(fpsbuf + fps_ptr * 4) = uVar8;
    if (iVar6 == 0x10) {
      iVar6 = 0;
    }
    fps_ptr = iVar6;
    if (pcVar4 != (gh_code *)0x0) {
      /* ★★★ R515 根修（更正 R514）：工厂 blx r1(SetFrameSkip) 实参是 **FrameSkip**，不是 uVar8。
       *   工厂 0x2b5f60-0x2b5f74 逐条：
       *     2b5f60 ldr  r3,[fp]      ; r3 = skipCounter
       *     2b5f64 cmp  r3,#0
       *     2b5f68 movgt r0,#1       ; r0  = (skipCounter>0)  = FrameSkip  ← SetFrameSkip 实参
       *     2b5f6c movle r0,#0
       *     2b5f70 movle lr,#1       ; lr  = (skipCounter<=0) = !FrameSkip ← fpsbuf 写入值(uVar8)
       *     2b5f74 movgt lr,#0
       *     2b5f78 b    0x2b5e20     ; → fpsbuf[fps_ptr]=lr；blx r1 时 r0=FrameSkip
       *   core @0x241c28 语义：参数≠0 ⇒ g_fba_frame=0（跳帧）；参数==0 ⇒ 翻转 index 并
       *   g_fba_frame=g_fba_frame_addr[index]（帧缓冲指针 ⇒ 出帧）。
       *   R514 误传 uVar8(=!FrameSkip)：正常帧(skipCounter=0) 时 uVar8=1 ⇒ SetFrameSkip(1)
       *   ⇒ 恒判"跳帧" ⇒ g_fba_frame 恒 0 ⇒ 恒无画面（40 轮实测同 39 轮）。
       *   传 FrameSkip：正常帧=0 ⇒ 出帧；跳帧(skipCounter>0)=1 ⇒ 停渲染 ✓。
       * 【回退】还原 `(*pcVar4)(uVar8)`。 */
      (*pcVar4)(FrameSkip);
    }
    ReadJoystickProc();
#ifdef CGM_ENABLE_SRAM
    /* ★ 目的 2：每帧 poll —— 完成"延迟建立的 SRAM 建立后首读 .srm" + "~5s 脏才落盘(fsync)"。
     *   ★ R256 根因：此前 poll 挂在 ReadJoystick()（菜单输入），而游戏主循环走的是
     *     ReadJoystickProc()，根本不经过 ReadJoystick ⇒ 断电保护从未生效，故挪到此处。 */
    (void)cgm_sram_poll_base();
#endif
    TurboKeyProcess();
    (*_retro_run)();
#ifdef CGM_DIAG_TRACE_INPUT
    /* R511：每帧（前 4 次 + 每 300 帧一次）retro_run 后的输入状态。
     *   a=joy_key_blob._0_4_  b=joy_key_blob._4_4_  —— 判 core 收到的输入是否被污染。 */
    { static unsigned pf; pf++;
      if (pf <= 4 || (pf % 300) == 0) {
        cgm_probe_io('f', (unsigned)joy_key_blob._0_4_, (unsigned)joy_key_blob._4_4_);
      }
    }
#endif
    if (bVar2) {
      LoadDefaultState();
      gettimeofday((timeval *)&outTimeVal,(__timezone_ptr_t)0x0);
      inTimeVal_blob._0_4_ = (int)outTimeVal;
      inTimeVal_blob._4_4_ = outTimeVal_blob._4_4_;
      diff_prev_global = 0;
      FrameCount0 = 0;
      skipCounter = 0;
      FrameCount = 0;
      initialTicks = (int)outTimeVal * 1000 + outTimeVal_blob._4_4_ / 1000;
      maxSkips = 2;
      if (pal_ntsc == 0) {
        fps = 0x3c;
      }
      else {
        fps = 0x32;
      }
    }
    bVar2 = false;
  } while( true );
}
