/* ============================================================
 * AudioProcess   @ 0x00026860   size=744B   callers=1
 * module: 01_main_emurun_joystick
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

#ifdef CGM_DIAG_TRACE_INPUT
extern void cgm_probe_io(int tag, unsigned a, unsigned b);
#endif

void AudioProcess(void)

{
#ifdef CGM_DIAG_TRACE_INPUT
  { static int ac; if (ac++ < 16) cgm_probe_io('A', (unsigned)Soundplayflag, (unsigned)(SoundPlayer_blob)._0_4_); }
#endif
  gh_byte bVar1;
  gh_byte bVar2;
  gh_u2 uVar3;
  gh_u2 uVar4;
  short sVar5;
  gh_u4 uVar6;
  gh_byte *pbVar7;
  short *psVar8;
  gh_byte *pbVar9;
  int iVar10;
  int iVar11;
  int iVar12;
  int iVar13;
  int iVar14;
  int *piVar15;
  gh_uint in_fpscr;
  float fVar16;
  float fVar17;
  float fVar18;
  gh_u1 *local_74;
  int local_70;
  short local_60 [4];
  timeval local_58;
  timeval local_50;
  struct timezone tStack_48;
  struct timezone tStack_40;
  
  if (((SoundPlayer_blob)._0_4_ != 0) && ((SoundPlayer_blob)._32_4_ = 0, (SoundPlayer_blob)._4_4_ == 1)) {
    Mp3DecodeLoop(0);
  }
  if (((SoundPlayer_blob)._36_4_ != 0) && ((SoundPlayer_blob)._68_4_ = 0, (SoundPlayer_blob)._40_4_ == 1)) {
    Mp3DecodeLoop(0);
  }
  fVar18 = 0.0;
  local_74 = SoundBuffer;
  local_70 = 0x3ceaf2;
  do {
    iVar11 = 0;
    *(gh_u2 *)(local_70 + -2) = 0;
    *(gh_u2 *)(local_74 + 2) = 0;
    piVar15 = (int *)SoundPlayer;
    do {
      iVar10 = *piVar15;
      /* ★ R587 防空指针混音崩溃（QEMU ambig 趟实测 SIGSEGV pc=0x5d7ab8 `ldrh r0,[r2,#2]` @0x2，
       *   栈返回 0x5d7d94 = mui_SoundplayThread 的 bl AudioProcess 后一条指令）：
       *   机制链（源码逐行核实，非 R587 引入的历史潜伏竞态）：
       *   · SoundPlay 的 MP3 分支先写 SoundPlayer[slot] 非空、再写 +0x18/+0x1c = 0，
       *     并把 +0x18/+0x1c 的清零放在覆盖 +0x00 指针之后；
       *   · Mp3DecodeLoop 在 MP3Decode() != 0 或 piVar4[4] != 0 的 break 两条提前 return 路径上
       *     不写 SoundPlayer[slot] +0x18；
       *   · 本 PCM 混音循环原先只判 `*piVar15 != 0` 就直接解引用 `piVar15[6]`（当前采样指针）与
       *     `piVar15[7]`（尾指针），导致半初始化/解码失败槽位读地址 0x0/0x2。
       *   保护：采样指针区间无效（空指针或起点 >= 尾点）时本轮跳过该槽混音（= 静音），
       *   正常 PCM（SoundPlay 已填 +0x18/+0x1c）与已解码 MP3 完全不受影响。 */
      if (iVar10 != 0 && piVar15[6] != 0 && piVar15[7] != 0
          && (int)piVar15[6] < (int)piVar15[7]) {
        fVar17 = (float)piVar15[8];
        in_fpscr = in_fpscr & 0xfffffff | (gh_uint)(fVar17 == fVar18) << 0x1e |
                   (gh_uint)(fVar18 <= fVar17) << 0x1d;
        bVar1 = (gh_byte)(in_fpscr >> 0x18);
        if (!(gh_bool)(bVar1 >> 5 & 1) || (gh_bool)(bVar1 >> 6)) {
          iVar13 = piVar15[3];
          iVar12 = piVar15[7];
          iVar14 = piVar15[2];
          do {
            if (iVar13 == 0) {
              psVar8 = (short *)piVar15[6];
              if (iVar14 == 0) {
                pbVar9 = (gh_byte *)((int)psVar8 + 1);
                sVar5 = (short)(char)*psVar8 << 8;
                piVar15[6] = (int)pbVar9;
                *(short *)((int)local_60 + iVar11) = sVar5;
              }
              else {
                pbVar9 = (gh_byte *)(psVar8 + 1);
                sVar5 = *psVar8;
                *(short *)((int)local_60 + iVar11) = sVar5;
                piVar15[6] = (int)pbVar9;
              }
              *(short *)((int)local_60 + iVar11 + 2) = sVar5;
            }
            else {
              pbVar7 = (gh_byte *)piVar15[6];
              if (iVar14 == 0) {
                pbVar9 = pbVar7 + 2;
                bVar1 = *pbVar7;
                piVar15[6] = (int)(pbVar7 + 1);
                bVar2 = pbVar7[1];
                *(gh_ushort *)((int)local_60 + iVar11) = (gh_ushort)bVar1 << 8;
                piVar15[6] = (int)pbVar9;
                *(gh_ushort *)((int)local_60 + iVar11 + 2) = (gh_ushort)bVar2 << 8;
              }
              else {
                uVar3 = *(gh_u2 *)pbVar7;
                pbVar9 = pbVar7 + 4;
                uVar4 = *(gh_u2 *)(pbVar7 + 2);
                piVar15[6] = (int)pbVar9;
                *(gh_u2 *)((int)local_60 + iVar11) = uVar3;
                *(gh_u2 *)((int)local_60 + iVar11 + 2) = uVar4;
              }
            }
            if (iVar12 <= (int)pbVar9) {
              if (piVar15[5] == 0) {
                *piVar15 = 0;
                break;
              }
              piVar15[6] = iVar10;
            }
            uVar6 = __aeabi_idiv((gh_uint)0xf4240,piVar15[4]);
            fVar16 = (float)VectorSignedToFloat(uVar6,(gh_byte)(in_fpscr >> 0x16) & 3);
            fVar17 = fVar16 + fVar17;
            in_fpscr = in_fpscr & 0xfffffff | (gh_uint)(fVar17 == fVar18) << 0x1e |
                       (gh_uint)(fVar18 <= fVar17) << 0x1d;
            piVar15[8] = (int)fVar17;
            bVar1 = (gh_byte)(in_fpscr >> 0x18);
          } while (!(gh_bool)(bVar1 >> 5 & 1) || (gh_bool)(bVar1 >> 6));
        }
        sVar5 = *(short *)((int)local_60 + iVar11 + 2);
        *(short *)(local_70 + -2) = *(short *)(local_70 + -2) + *(short *)((int)local_60 + iVar11);
        *(short *)(local_74 + 2) = sVar5 + *(short *)(local_74 + 2);
      }
      iVar11 = iVar11 + 4;
      piVar15 = piVar15 + 9;
    } while (iVar11 != 8);
    fVar18 = fVar18 + 22.0;
    *(short *)(local_70 + -2) = *(short *)(local_70 + -2) / 2;
    *(short *)(local_74 + 2) = *(short *)(local_74 + 2) / 2;
    local_74 = local_74 + 4;
    local_70 = local_70 + 4;
    if (local_74 == (gh_u1 *)0x3cf66c) {
      gettimeofday(&local_58,&tStack_48);
      PlaySound(SoundBuffer,0x2df);
      gettimeofday(&local_50,&tStack_40);
      if (5000 < ((local_50.tv_sec - local_58.tv_sec) * 1000000 + local_50.tv_usec) -
                 local_58.tv_usec) {
        /* ★ R327：Ghidra 还原变参漏参（spec=3 args=0 ⇒ %d/%06d/%d 读野寄存器 UB）。
         *   语义复原：起止时刻 + 耗时（与上方 if 判据同式）。 */
        RARCH_LOG("[%d.%06d] ++++ AudioProcess timer over %dus ++++\n",
                  (int)local_58.tv_sec, (int)local_58.tv_usec,
                  (int)(((local_50.tv_sec - local_58.tv_sec) * 1000000 + local_50.tv_usec) -
                        local_58.tv_usec));
        errorcount = errorcount + 1;
      }
      return;
    }
  } while( true );
}
