/* ============================================================
 * SoundPlay   @ 0x00022520   size=380B   callers=16
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

void SoundPlay(int param_1,int *param_2)

{
  int *piVar1;
  void *pvVar2;
  int iVar3;
  int iVar4;
  int iVar6;
  
  if (param_2[1] != 1) {
    iVar3 = param_2[1];
    iVar4 = param_2[2];
    iVar6 = param_2[3];
    param_1 = param_1 * 0x24;
    *(int *)(SoundPlayer + param_1) = *param_2;
    *(int *)(SoundPlayer + param_1 + 4) = iVar3;
    *(int *)(SoundPlayer + param_1 + 8) = iVar4;
    *(int *)(SoundPlayer + param_1 + 0xc) = iVar6;
    iVar3 = param_2[5];
    iVar4 = param_2[6];
    iVar6 = param_2[7];
    *(int *)(SoundPlayer + param_1 + 0x10) = param_2[4];
    *(int *)(SoundPlayer + param_1 + 0x14) = iVar3;
    *(int *)(SoundPlayer + param_1 + 0x18) = iVar4;
    *(int *)(SoundPlayer + param_1 + 0x1c) = iVar6;
    *(int *)(SoundPlayer + param_1 + 0x20) = param_2[8];
    return;
  }
  piVar1 = malloc(0x28);
  /* ★ R566（48/49 号同源 crash 根治）：删除"半初始化发布"。
   *   原厂反汇编 5c2134 先写 SoundPlayer[slot].0=源MP3指针、5c213c 写 .4=1，
   *   直到 5c21fc 才覆盖 .0=piVar1 —— 音频线程在窗口内读到 .0!=0 && .4==1，
   *   把"源 MP3 数据"当 piVar1 结构解引用（piVar4[3]=源数据偏移12字节=0）⇒ memcpy(NULL) 崩。
   *   49号铁证：r0=0(dest) r6=b49f4008(源数据堆指针) pc=memcpy lr=Mp3DecodeLoop+0x134。
   *   根治：.0 在发布前**永不**指向源指针；piVar1 全部字段先私初始化，release 屏障后最后写 .0。 */
  *(gh_u1 *)(piVar1 + 4) = 0;
  iVar4 = param_2[2];
  iVar3 = param_2[3];
  iVar6 = param_2[4];
  piVar1[1] = *param_2;
  iVar3 = (iVar6 * (iVar3 * (iVar4 + 1) + iVar4 + 1)) / 0x3c;
  piVar1[2] = iVar3;
  pvVar2 = malloc(iVar3 + 0x900);
  piVar1[3] = (int)pvVar2;
  iVar3 = (int)MP3InitDecoder();
  *piVar1 = iVar3;
  if (iVar3 == 0) {
    RARCH_LOG("** Cannot initialize MP3 decoder.\r\n");
  }
  iVar3 = param_2[7];
  iVar4 = param_2[6];
  piVar1[9] = piVar1[3];
  iVar3 = iVar3 - iVar4;
  piVar1[5] = 0;
  piVar1[6] = iVar3;
  while( true ) {
    iVar4 = MP3FindSyncWord((gh_byte *)piVar1[1],iVar3);
    iVar3 = 0;
    if (-1 < iVar4) break;
    piVar1[6] = 0;
  }
  iVar6 = piVar1[6];
  param_1 = param_1 * 0x24;
  iVar3 = piVar1[1];
  piVar1[1] = iVar3 + iVar4;
  piVar1[7] = iVar3 + iVar4;
  piVar1[6] = iVar6 - iVar4;
  piVar1[8] = iVar6 - iVar4;   /* ★ R566：piVar1[8] 也必须在发布前就位（原代码在 .0 发布后才写 = 第二处半初始化） */
  /* ★ R566：一次性完整发布。先写判别符+数据字段，release 屏障后再写 .0=piVar1，
   *   使音频线程观察到 .0 时 piVar1 全部字段必已可见（publication safety）。 */
  *(int *)(SoundPlayer + param_1 + 4)   = 1;            /* .4 = MP3 判别符 */
  *(int *)(SoundPlayer + param_1 + 8)   = param_2[2];
  *(int *)(SoundPlayer + param_1 + 0xc) = param_2[3];
  *(int *)(SoundPlayer + param_1 + 0x10) = param_2[4];
  *(int *)(SoundPlayer + param_1 + 0x14) = param_2[5];
  *(gh_u4 *)(SoundPlayer + param_1 + 0x18) = 0;
  *(gh_u4 *)(SoundPlayer + param_1 + 0x1c) = 0;
  *(int *)(SoundPlayer + param_1 + 0x20) = param_2[8];
  __sync_synchronize();                                  /* release barrier */
  *(int **)(SoundPlayer + param_1) = piVar1;             /* .0 最后发布 */
  return;
}
