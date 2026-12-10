/* ============================================================
 * Core_Load   @ 0x002b6f58   size=900B   callers=3
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);  /* R509：游戏加载链路铁证探针 */
#endif

gh_u4 Core_Load(char *param_1,char *param_2)

{
  int iVar1;
  gh_code *pcVar2;
  long lVar3;
  char local_184 [100];
  char acStack_120 [256];
  
  n_input_width = 0x140;
  n_input_height = 0xe0;
  n_input_visible_width = 0x100;
  n_input_visible_height = 0xe0;
  screen_w = 0x100;
  screen_x = 0;
  /* ★ 2026-10-23 修 UB：原句 `RARCH_LOG("with cores:%s\n")` **漏传实参**，
   *   %s 读到寄存器/栈垃圾 ⇒ 日志永远打 `(null)`（曾误导我把"core 名为空"当成根因）。
   *   补上 param_2（core 名）与 Filetype（便于判定走了哪个分支）。 */
  RARCH_LOG("with cores:%s (Filetype=%x)\n",param_2,(unsigned)(unsigned short)Filetype);
  sprintf(acStack_120,"%s/cores/%s.cfg",work_path,param_2);
  memset(corecfg,0,16000);
  get_items_from_file(acStack_120,corecfg);
  sprintf(acStack_120,"%s/cores/%s",work_path,param_2);
  handle_emurun = dlopen(acStack_120,2);
  if (handle_emurun == 0) {
    RARCH_LOG("open %s fail\n",acStack_120);
    return 0;
  }
  _retro_is_support = (gh_code *)dlsym(handle_emurun,"retro_is_support");
  if (_retro_is_support != (gh_code *)0x0) {
    iVar1 = (*_retro_is_support)(param_1);
    if (iVar1 < 0) {
      RARCH_LOG("unsupport this game rom\n");
      dlclose(handle_emurun);
      return 0;
    }
    RARCH_LOG("support this game rom\n");
  }
  iVar1 = Load_Proc1((char *)DAT_002dbcb4);
  if (iVar1 == 0) {
    return 0;
  }
  run_process("retro_set_progress_callback",(gh_code *)progress);
  strcpy(fileName,param_1);
  if ((short)Filetype == 0x800) {
    _retro_set_device = (gh_code *)dlsym(handle_emurun,"retro_set_controller_port_device");
    if (_retro_set_device == (gh_code *)0x0) {
      RARCH_LOG("find retro_set_controller_port_device process fail \n");
    }
    else {
      get_value_from_items("device0_type",local_184,items,0x40);
      pcVar2 = _retro_set_device;
      if (local_184[0] != '\0') {
        lVar3 = strtol(local_184,(char **)0x0,10);
        (*pcVar2)(0,lVar3);
      }
      get_value_from_items("device1_type",local_184,items,0x40);
      pcVar2 = _retro_set_device;
      if (local_184[0] != '\0') {
        lVar3 = strtol(local_184,(char **)0x0,10);
        (*pcVar2)(1,lVar3);
      }
    }
  }
  game_blob._0_4_ = fileName;
  game_blob._4_4_ = ZIP_BUF;
  game_blob._8_4_ = ZIP_BUF_SIZE;
  pcVar2 = (gh_code *)dlsym(handle_emurun,"retro_load_game");
  if (pcVar2 == (gh_code *)0x0) {
    RARCH_LOG("find retro_load_game process fail \n");
  }
  else {
    iVar1 = (*pcVar2)(game);
    RARCH_LOG("retcode:%d\n",iVar1);
#ifdef CGM_DIAG_TRACE_INPUT
    /* R509：Core_Load（MD/其他目录）retro_load_game 返回值。a=retcode b=ZIP_BUF_SIZE */
    cgm_probe_io('C', (unsigned)iVar1, (unsigned)ZIP_BUF_SIZE);
#endif
    if (iVar1 == 0) {
      run_process("retro_unload_game",0);
      run_process("retro_deinit",0);
      dlclose(handle_emurun);
    }
    else {
      Load_Proc2();
      video_driver_set_rotation(0xff00);
    }
  }
  video_driver_set_colormode(0);
  /* DAT_002ddd74 是**不完整数组**（unsigned char[]）⇒ 直接用数组名（等价于 &DAT_... 的数值，
   * 但类型正确）。`proto.h` 里 RARCH_LOG 现在是**真变参原型**，传 `&数组` 会触发
   * -Wincompatible-pointer-types（unsigned char (*)[] → char *）。 */
  RARCH_LOG(DAT_002ddd74);
  return 0;
}
