/* ============================================================
 * environment   @ 0x002b4f98   size=476B   callers=0
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"
#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);  /* R510：environment case 序列铁证探针 */
#endif

gh_u4 environment(int param_1,gh_uint *param_2)

{
#ifdef CGM_DIAG_TRACE_INPUT
  /* R510：记录 core 调用的每个 environment case（仅首次见到的 case 打点，位图去重不刷屏）。
   *   a=cmd 编号  b=param_2 首值（判空读；对 GET 类 case 是指针值，对 SET_PIXEL_FORMAT 是格式码）。
   *   目的：定位「retro_load_game 成功但 core 永不调 video_refresh」= 视频链路断在哪个 case 被拒/未处理。 */
  { static unsigned long long mseen = 0;
    if (param_1 >= 0 && param_1 < 64 && !((mseen >> param_1) & 1)) {
      mseen |= (1ULL << param_1);
      cgm_probe_io('m', (unsigned)param_1, param_2 ? (unsigned)*param_2 : 0);
    }
  }
#endif
  gh_u2 uVar1;
  char *pcVar2;
  char *pcVar3;
  gh_u4 uVar4;
  gh_u1 *puVar5;
  
  if (param_1 == 10) {
    use_rgb_8888 = 0;
    if (*param_2 == 2) {
      use_rgb_8888 = 0;
      return 1;
    }
    if (*param_2 == 1) {
      use_rgb_8888 = 1;
      video_driver_set_colormode(1);
      return 1;
    }
LAB_002b4fe0:
    uVar4 = 0;
  }
  else {
    if (param_1 == 0x1b) {
      *param_2 = (gh_uint)log_dummy;
      return 1;
    }
    if (param_1 == 1) {
      rotation = *param_2;
      if ((rotation != 0) && (soft_rotation != 0)) {
        if (rotation_buff != (void *)0x0) {
          free(rotation_buff);
        }
        rotation_buff = malloc(0x96000);
        return 1;
      }
      video_driver_set_rotation(rotation | 0xff00);
      return 1;
    }
    if (param_1 == 0x25) {
      param_2[8] = 0;
      param_2[9] = 0x40e58880;
      return 1;
    }
    if (param_1 == 9) {
      puVar5 = &system_directory;
      pcVar2 = stpcpy(&system_directory,work_path);
      pcVar3 = "cores";
    }
    else {
      if (param_1 != 0x1f) {
        if (((param_1 == 0xf) && (corecfg[0] != '\0')) &&
           (get_value_from_items((char *)*param_2,environment_str,corecfg,0x40), environment_str[0] != '\0')
           ) {
          param_2[1] = (gh_uint)environment_str;
          return 1;
        }
        goto LAB_002b4fe0;
      }
      puVar5 = save_directory;
      pcVar2 = stpcpy(save_directory,work_path);
      pcVar3 = "saves";
    }
    uVar4 = 1;
    uVar1 = *(gh_u2 *)(pcVar3 + 4);
    *(gh_u4 *)pcVar2 = *(gh_u4 *)pcVar3;
    *(gh_u2 *)(pcVar2 + 4) = uVar1;
    *param_2 = (gh_uint)puVar5;
  }
  return uVar4;
}
