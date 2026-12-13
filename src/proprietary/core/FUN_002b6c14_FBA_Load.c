/* ============================================================
 * FBA_Load   @ 0x002b6c14   size=704B   callers=1
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);  /* R509：游戏加载链路铁证探针 */
#endif

gh_u4 FBA_Load(char *param_1, ...)   /* R284：变参原型（工厂调用点 1/2 参并存）；.text 与非变参一致 */

{
  int iVar1;
  gh_u4 uVar2;
  gh_code *pcVar3;
  char **ppcVar4;

  /* ★★★ 2026-09-23（GAP 16.99）：工厂在栈上是一个 **10 槽指针数组**（-0x150 … -0x12c，40 B 连续）。
   *
   * Ghidra 按**类型推断**把它拆成了 10 个独立局部量（Ghidra 名 -> 槽号 / 偏移）：
   *     local_150                                  -> core_path[0]   -0x150
   *     local_14c[0..3]                            -> core_path[1..4] -0x14c…-0x140
   *     uStack_13c / 138 / 134 / 130 / 12c         -> core_path[5..9] -0x13c…-0x12c
   * 而原指令是 `ppcVar4 = &local_150; ppcVar4 = ppcVar4 + 1;` —— **跨对象步进**。
   * 在 C 里「取局部标量的地址再 +1」是**未定义行为**：GCC/clang 允许假定越界指针不被解引用，
   * 于是把后续槽的**全部写入删除**（DCE）。
   *
   * 实测（单变量：同一份源、同一 zigcc / 同一 CFLAGS，只改优化级别）：
   *     -O0  .o 的 UNDEF 里工厂数据引用 = 11 个
   *            DAT_003b012c, DAT_003b0130, 0134, 0138, 013c, 0140, 0144, 0148, 014c, 0150, DAT_002dbcb4
   *     -Os  .o 的 UNDEF 里工厂数据引用 =  2 个（只剩 DAT_003b012c 与 DAT_002dbcb4）
   *   ⇒ **9 个引用被消除** ⇒ 原厂「10 条候选 core 路径」的链退化成 1 条 ⇒ 语义发散。
   *
   * 修法：按工厂**真实结构**还原成一个数组 —— 每个槽的偏移与总字节数逐字节不变，
   * 步进因此合法，10 条路径全部保留。槽名对照保留在赋值行的行尾注释里，便于与反汇编逐条核对。
   */
  char *core_path[10];      /* [0]=local_150 [1..4]=local_14c[0..3] [5..9]=uStack_13c..uStack_12c */
  char acStack_128 [260];
  
  core_path[0] = (char *)DAT_003b012c;   /* local_150   */
  core_path[1] = (char *)DAT_003b0130;   /* local_14c[0] */
  core_path[2] = (char *)DAT_003b0134;   /* local_14c[1] */
  core_path[3] = (char *)DAT_003b0138;   /* local_14c[2] */
  ppcVar4 = core_path;                   /* 原: ppcVar4 = &local_150; */
  core_path[4] = (char *)DAT_003b013c;   /* local_14c[3] */
  core_path[5] = (char *)DAT_003b0140;   /* uStack_13c  */
  core_path[6] = (char *)DAT_003b0144;   /* uStack_138  */
  core_path[7] = (char *)DAT_003b0148;   /* uStack_134  */
  core_path[8] = (char *)DAT_003b014c;   /* uStack_130  */
  core_path[9] = (char *)DAT_003b0150;   /* uStack_12c  */
  n_input_width = 0x140;
  n_input_height = 0xf0;
  n_input_visible_width = 0x140;
  n_input_visible_height = 0xf0;
  screen_w = 0x140;
  screen_x = 0;
  strcpy(fileName,param_1);
#ifdef CGM_DIAG_TRACE_INPUT
  /* R512：strcpy 前先打 FBA_Load 入参 param_1 前 16B（4 段×4B，无 shift UB）——
   *   区分「调用方传入的路径已坏」vs「strcpy 之后被覆盖」。
   *   a=段号 k=0..3  b=p[k*4..k*4+3] 小端合并（4 字节恰填满 u32，无 UB）。 */
  { const unsigned char *q = (const unsigned char *)param_1; int k2;
    for (k2 = 0; k2 < 4; k2++) {
      unsigned v2 = (unsigned)q[k2*4] | ((unsigned)q[k2*4+1] << 8) |
                    ((unsigned)q[k2*4+2] << 16) | ((unsigned)q[k2*4+3] << 24);
      cgm_probe_io('Q', (unsigned)k2, v2);
    }
  }
#endif
  /* ★ 2026-10-13（P1-1 对表取证定案）：工厂反汇编 0x2b6d6c-0x2b6d78 证实
   * sprintf 为 **4 参**调用 —— r3 在两处装载当前候选 core 名指针：
   *   首次入口 0x2b6cc0: ldr r3,[sp,#16]  = core_path[0]（libemu_neogeo.so）
   *   循环轮次 0x2b6d5c / 0x2b6db0: ldr r3,[r5,#4]!（pre-index 自增）
   * 之后 0x2b6d6c-0x2b6d74 仅 mov r2,r8(work_path)/r1,r9("%s/cores/%s")/r0,r4(buf)，
   * **r3 从未被覆盖** ⇒ 第 2 个 %s 的变参 = 当前候选 core 名。
   * 证据文件：report/_fba_load_factory.asm（云端 objdump 原件）。
   * 此前重建漏传第 4 参 ⇒ dlopen 路径字符串缺 core 名段（读未定义 r3 残值）= 重建 bug，本轮根修。
   */
  if (*core_path[0] != '\0') {           /* 原: if (*local_150 != '\0') */
    do {
      while( true ) {
        sprintf(acStack_128,"%s/cores/%s",work_path,*ppcVar4);
        handle_emurun = dlopen(acStack_128,2);
        if (handle_emurun != 0) break;
        uVar2 = (gh_u4)dlerror();
        RARCH_LOG("open %s fail,%s \n",acStack_128,uVar2);
        ppcVar4 = ppcVar4 + 1;
        if (**ppcVar4 == '\0') {
          return 0;
        }
      }
      _retro_is_support = (gh_code *)dlsym(handle_emurun,"retro_is_support");
      if (((_retro_is_support != (gh_code *)0x0) && (iVar1 = (*_retro_is_support)(param_1), -1 < iVar1)
          ) && (iVar1 = Load_Proc1(DAT_002dbcb4), iVar1 != 0)) {
        run_process("retro_set_progress_callback",(gh_code *)progress);
        game_blob._0_4_ = fileName;
        game_blob._4_4_ = 0;
        game_blob._8_4_ = 0;
        progress_stepcount = 0;
#ifdef CGM_DIAG_TRACE_INPUT
        /* R512：game.path（fileName）内容按 4B 一段打（无 shift UB；上一版 8B/段有 UB 不可信）。
         *   a=段号 k=0..7  b=p[k*4..k*4+3] 小端。 */
        { const unsigned char *p = (const unsigned char *)fileName; int k;
          for (k = 0; k < 8; k++) {
            unsigned v = (unsigned)p[k*4] | ((unsigned)p[k*4+1] << 8) |
                         ((unsigned)p[k*4+2] << 16) | ((unsigned)p[k*4+3] << 24);
            cgm_probe_io('P', (unsigned)k, v);
          }
        }
#endif
        pcVar3 = (gh_code *)dlsym(handle_emurun,"retro_load_game");
        if ((pcVar3 != (gh_code *)0x0) && (iVar1 = (*pcVar3)(game), iVar1 != 0)) {
#ifdef CGM_DIAG_TRACE_INPUT
          /* R509：core 侧段，retro_load_game 返回非0=成功 且随后进 Load_Proc2。
           *   a=load_game返回值(非0)  b=retro_is_support返回值(>=0) */
          cgm_probe_io('L', (unsigned)iVar1, (unsigned)game_blob._8_4_);
#endif
          RARCH_LOG("use %s to run %s\n",acStack_128,fileName);
          Load_Proc2();
          rotation = 0;
          if (soft_rotation == 0) {
            video_driver_set_rotation(0xff00);
          }
          else if (rotation_buff != (void *)0x0) {
            free(rotation_buff);
            rotation_buff = (void *)0x0;
          }
          video_driver_set_rotation(0xff00);
          RARCH_LOG("Exit fba here \n");
          return 0;
        }
        run_process("retro_unload_game",0);
        run_process("retro_deinit",0);
#ifdef CGM_DIAG_TRACE_INPUT
        /* R509：retro_load_game 返回 0/false（失败）——35轮无画面最可疑分支。
         *   a=load_game返回值(0)  b=game_blob._8_4_(data size) */
        cgm_probe_io('l', (unsigned)iVar1, (unsigned)game_blob._8_4_);
#endif
      }
      RARCH_LOG("%s unsupport.\n",acStack_128);
      dlclose(handle_emurun);
      ppcVar4 = ppcVar4 + 1;
    } while (**ppcVar4 != '\0');
  }
  return 0;
}
