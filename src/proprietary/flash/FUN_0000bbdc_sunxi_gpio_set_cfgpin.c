#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

/* ★ R451（2026-12-07）：按工厂机器码（0xbbdc，256B）补齐实体（Ghidra 空 if 体=反编译偏差）。
 *   铁证：GPIO0→*(GPIO0+4) bit3(0x8)、GPIO1→*(GPIO1+4) bit0(0x1)、GPIO2→*(GPIO2+4) bit1(0x2)
 *   （+4 = SWPORTA_CTL/CFG 寄存器），set/clear 后 return 0。volatile 字写（MMIO 纪律）。 */
gh_u4 sunxi_gpio_set_cfgpin(int param_1,int param_2)

{
  if (param_1 == 0) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)((unsigned char *)GPIO0 + 4) |= 8u;
    }
    else {
      *(volatile gh_u4 *)((unsigned char *)GPIO0 + 4) &= ~8u;
    }
    return 0;
  }
  if (param_1 == 1) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)((unsigned char *)GPIO1 + 4) |= 1u;
    }
    else {
      *(volatile gh_u4 *)((unsigned char *)GPIO1 + 4) &= ~1u;
    }
    return 0;
  }
  if (param_1 == 2) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)((unsigned char *)GPIO2 + 4) |= 2u;
    }
    else {
      *(volatile gh_u4 *)((unsigned char *)GPIO2 + 4) &= ~2u;
    }
    return 0;
  }
  return 0;
}
