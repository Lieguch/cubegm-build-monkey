/* ============================================================================
 * pnp_rebuild_stubs.c —— 复刻侧入口链测试的**最小闭包**（仅测试用，不入产物）
 *
 * 为什么需要：
 *   复刻侧测试只链 4 份**产物自身的** .o：
 *     FUN_0000c7d8_ReadJoystickProc.o   ← 产物入口
 *     cgm_readusbjoy_evdev.o            ← ReadUSBJoy 的 evdev 替换实现
 *     cgm_evdev_gamepad.o               ← evdev 主通道
 *     factory_local.o                   ← 全局变量（产物也链它）
 *   这 4 份之外，`ReadUSBJoy` 的原厂**回退分支**（rkj_joydev_path）还引用了
 *   三个原厂函数。它们**在主通道（evdev）下不会被调用** —— 本文件提供带计数
 *   的替身，并**断言计数为 0**：
 *     · 计数为 0 ⇒ evdev 主通道真的接管了（没有偷偷走回退）
 *     · 计数 > 0 ⇒ 回退路径被走到了 ⇒ 那正是"evdev 没生效"的铁证，测试应报错
 *
 * 这不是"打桩伪造成功"：它不改变任何被断言的行为，只是让"未被调用的回退分支"
 * 可以链接。所有断言仍读产物真实的 joy_key 位域。
 * ============================================================================ */
#include <stdio.h>
#include <stdarg.h>

unsigned int g_joydev_fallback_calls;

/* 原厂回退路径的三个依赖（主通道不调用） */
void spi_printf(char *fmt, ...)
{
    va_list ap;
    g_joydev_fallback_calls++;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

unsigned int GetInputInfo(char *a, char *b)
{
    (void)a; (void)b;
    g_joydev_fallback_calls++;
    return 0;
}

unsigned int GetJoystickConfig(void *p1, unsigned p2, unsigned p3, unsigned p4)
{
    (void)p1; (void)p2; (void)p3; (void)p4;
    g_joydev_fallback_calls++;
    return 0;
}
