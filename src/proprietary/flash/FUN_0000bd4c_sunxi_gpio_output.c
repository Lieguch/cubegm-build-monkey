#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

/* ★ R451（2026-12-07）：按工厂机器码（0xbd4c，256B）补齐实体——Ghidra 伪代码把
 *   寄存器写显示为空 if 体（反编译偏差）。工厂铁证：
 *   GPIO0→*(GPIO0+0) bit3(0x8)、GPIO1→*(GPIO1+0) bit0(0x1)、GPIO2→*(GPIO2+0) bit1(0x2)，
 *   set/clear 后 return 0；param_1∉{0,1,2} ⇒ return 0。volatile 字写（MMIO 纪律）。 */
gh_u4 sunxi_gpio_output(int param_1,int param_2)

{
  if (param_1 == 0) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)GPIO0 |= 8u;
    }
    else {
      *(volatile gh_u4 *)GPIO0 &= ~8u;
    }
    return 0;
  }
  if (param_1 == 1) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)GPIO1 |= 1u;
    }
    else {
      *(volatile gh_u4 *)GPIO1 &= ~1u;
    }
    return 0;
  }
  if (param_1 == 2) {
    if (param_2 != 0) {
      *(volatile gh_u4 *)GPIO2 |= 2u;
    }
    else {
      *(volatile gh_u4 *)GPIO2 &= ~2u;
    }
    return 0;
  }
  return 0;
}
