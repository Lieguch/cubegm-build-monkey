/* test_menu_p1p2.c —— R586 菜单输入 P1/P2 回退与去抖单测
 * 直接 #include 产品的 FUN_0000c8f0_ReadJoystick.c 与 mui_ReadJoystick，桩掉外部依赖。
 */
#include <stdio.h>
#include <stdlib.h>

#define CGM_DIAG_TRACE_INPUT 1
static unsigned pj_a[4096], pj_b[4096]; static int pj_n;
void cgm_probe_io(int tag, unsigned a, unsigned b)
{ if (tag == 'N' && pj_n < 4096) { pj_a[pj_n] = a; pj_b[pj_n] = b; pj_n++; } }
void cgm_probe_tick(void) {}
void ReadJoystickProc(void) {}   /* 桩：测试直接改 joy_key 全局 */

/* 产品 globals.h 声明的外部符号在测试内自行定义（不引 globals.h 以免冲突） */
unsigned char joy_key[16];
unsigned int Joy1_Delay, Joy1_Press, joytemp0, joytemp1;

#define main cgm_proto_main_decl
#include "../src/compat/ghidra_compat.h"
#include "../src/proprietary/input/FUN_0000c8f0_ReadJoystick.c"
#undef main
#include "../src/proprietary/mui/FUN_0002141c_mui_ReadJoystick.c"

static int fails, passes;
static void chk(int c, const char *m) { if (c) { passes++; printf("  PASS %s\n", m); } else { fails++; printf("  FAIL %s\n", m); } }
static void set_p(int slot, unsigned int v) { unsigned int *p = (unsigned int *)joy_key; p[slot] = v; }

int main(void)
{
    /* 1) P1 有键 -> 返回 P1 */
    set_p(0, 0x4000); set_p(1, 0);
    chk(ReadJoystick() == 0x4000, "P1 有值 -> 返回 P1");

    /* 2) P1=0、P2 有值 -> 回退返回 P2（61号 1拖1 场景） */
    for (int i = 0; i < 10; i++) ReadJoystick();  /* 松开 */
    set_p(0, 0); set_p(1, 0x0400);
    chk(ReadJoystick() == 0x0400, "P1=0 且 P2 有 L 键 -> 回退返回 P2（旧版恒 0 = 菜单无反应）");
    chk((mui_ReadJoystick() & ~0xefffffffu) == 0, "mui_ReadJoystick 掩码正确（只清 0x10000000 位）");

    /* 3) P1 也有值 -> P1 优先且不合并 */
    Joy1_Press = 0; Joy1_Delay = 0;
    set_p(0, 0x2000); set_p(1, 0x400);
    unsigned int r = ReadJoystick();
    chk(r == 0x2000, "P1/P2 同时有值 -> 只取 P1 单值（不合并成组合位）");

    /* 4) 去抖行为保持：同值持续 <0x27 帧返回 0，之后重发 */
    Joy1_Press = 0; Joy1_Delay = 0; joytemp0 = joytemp1 = 0;
    set_p(0, 0x800); set_p(1, 0);
    unsigned int first = ReadJoystick();
    unsigned int second = ReadJoystick();
    chk(first == 0x800 && second == 0, "去抖不变：首帧放行，同值下一帧为 0");

    /* 5) 双手柄同时按不同键时，只要 P1 非零就只返回 P1 */
    set_p(0, 0x10); set_p(1, 0x2000); Joy1_Press = 0; Joy1_Delay = 0;
    chk(ReadJoystick() == 0x10, "P1 方向 + P2 按键 -> 菜单只收 P1");

    printf("== MENU SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
