#ifndef GLIBC_COMPAT_H
#define GLIBC_COMPAT_H
/* ★★ R451m（2026-12-07）：C23 重定向免疫 —— 单变量铁证：Debian gcc14 + glibc 2.41 头
 *   在 _GNU_SOURCE 下把 atoi/atol/strtol 编译成 __isoc23_strtol@GLIBC_2.38（-std=gnu11
 *   也无法阻止，实测）⇒ shim 产物在 2.29 sysroot/设备上加载失败
 *   （"version `GLIBC_2.38' not found"）。
 *   根治：显式把符号引用绑定到设备存在的旧版本定义（atoi/atol 自 GLIBC_2.0 起存在）。
 *   asm 符号名含 @version ⇒ ld 生成对该版本定义的 UND 绑定，而非 C23 重定向名。 */
extern int  atoi(const char *) __asm__("atoi@GLIBC_2.4");
extern long atol(const char *) __asm__("atol@GLIBC_2.4");
#endif
