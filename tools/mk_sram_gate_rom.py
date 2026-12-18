#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mk_sram_gate_rom.py —— 生成 CI 用的**自制** Mega Drive ROM 夹具（无版权内容）。

目的：让 SRAM TWOPASS 门禁能在 CI 里跑（不能带商业 ROM）。
依据（内核外权威源码，原文见 PLAN R561）：
  PicoDrive pico/cart.c  PicoCartDetect():
      if (Pico.rom[MEM_BE2(0x1B0)] == 'R' && Pico.rom[MEM_BE2(0x1B1)] == 'A') {
          Pico.sv.start = rom_read32(0x1B4) & ~0xff000001;
          Pico.sv.end   = (rom_read32(0x1B8) & ~0xff000000) | 1;
          ...
          Pico.sv.flags |= SRF_ENABLED;
      }
      ... Pico.sv.size = Pico.sv.end - Pico.sv.start + 1;
⇒ 头 0x1B0='RA' + start=0x00200001 + end=0x00203FFF ⇒ SRAM size = 16384（= 0x4000）。

自制 68k 程序（写入 16384 字节递增 pattern）：
      0x200: lea 0x00200000.l, a0      ; 41F9 0020 0000
      0x206: move.w #0x3FFF, d0        ; 303C 3FFF
      0x20A: moveq #0, d1              ; 7200
   fill:0x20C: move.b d1, (a0)+        ; 10C1
      0x20E: addq.b #1, d1             ; 5201
      0x210: dbra d0, fill             ; 51C8 FFF8   (target 0x20C)
      0x214: bra.s .                   ; 60FE        (原地死循环)
输出：<out> 文件，字节 = 上面构造的 ROM 镜像。
"""
import struct
import sys


def build():
    size = 0x8000  # 32 KiB（4 的倍数）
    rom = bytearray(size)

    # ---- 68k 向量表：SSP / 复位 PC ----
    struct.pack_into(">I", rom, 0x000, 0x00FFFFFC)   # initial SSP (RAM 顶部)
    struct.pack_into(">I", rom, 0x004, 0x00000200)   # initial PC → 代码

    # ---- 0x100 头（PicoDrive 不校验 "SEGA"，但按标准填）----
    title_dom = b"SRAM GATE TEST ROM".ljust(48, b" ")
    title_ovs = b"SRAM GATE TEST ROM".ljust(48, b" ")
    rom[0x100:0x110] = b"SEGA MEGA DRIVE "
    rom[0x110:0x120] = b"(C)GATE 2026.DEC".ljust(16, b" ")
    rom[0x120:0x150] = title_dom
    rom[0x150:0x180] = title_ovs
    rom[0x180:0x18E] = b"GM 00000000-00".ljust(14, b" ")
    struct.pack_into(">H", rom, 0x18E, 0)            # checksum（不在判据内）
    rom[0x190:0x1A0] = b"J               "
    struct.pack_into(">I", rom, 0x1A0, 0x00000000)   # ROM start
    struct.pack_into(">I", rom, 0x1A4, size - 1)     # ROM end
    struct.pack_into(">I", rom, 0x1A8, 0x00FF0000)   # RAM start
    struct.pack_into(">I", rom, 0x1AC, 0x00FFFFFF)   # RAM end
    # ---- ★ SRAM 头（判据核心）----
    rom[0x1B0:0x1B2] = b"RA"
    rom[0x1B2:0x1B4] = bytes([0xF8, 0x20])           # 按社区文档（picodrive 只看 0x1B3 bit6）
    struct.pack_into(">I", rom, 0x1B4, 0x00200001)   # start（|1 对齐）
    struct.pack_into(">I", rom, 0x1B8, 0x00203FFF)   # end
    rom[0x1BC:0x1BC + 12] = b"            "
    rom[0x1C8:0x1C8 + 40] = b" " * 40
    rom[0x1F0:0x1F3] = b"J  "

    # ---- 68k 程序 @0x200：字节状态机（**byte** 读写；word 写实测只落 1 字节）----
    #   为什么用字节状态机而不是计数器：
    #     · picodrive 的 SRAM 是 8 位：`move.w #0xA5A5,(a0)` 实测只落 0xA5（_r561d：
    #       BE16=0xa500）⇒ 16/32 位状态比较永远不成立；
    #     · 计数器/级联状态机（0→A5→5A→5B）实测从零起步也收敛到终态（PASS2 分不出"是否回读"）。
    #   状态机（只有两个有动作的状态，其余稳定）：
    #       0x00  -> 写 0xA5    （PASS1 从零档起步的唯一结果）
    #       0x5A  -> 写 0x5B    （PASS2 staged 0x5A 时才会走；0x5B 只能来自"读到 0x5A"）
    #       else  -> 不动
    #   ⇒ PASS1 出 0xA5；PASS2 staged 0x5A → 出 0x5B（没 load 则停在 0xA5）。
    #   （0x21C 起 = 写 0x5B 分支；0x222 起 = 写 0xA5 分支；编好后逐条核对 offset）
    code = bytes.fromhex(
        "41F900200000"      # 0x200 lea 0x00200000.l, a0
        "1010"              # 0x206 loop: move.b (a0), d0
        "4A00"              # 0x208 tst.b d0
        "671A"             # 0x20A beq.s -> 0x226 (W_A5)   pc=0x20C +0x1A = 0x226
        "0C00005A"          # 0x20C cmpi.b #0x5A, d0
        "670A"              # 0x210 beq.s -> 0x21C (W_5B)   pc=0x212 +0x0A = 0x21C
        "60F2"              # 0x212 bra.s -> 0x206 (loop)   pc=0x214 -0x0E = 0x206
        "4E71"              # 0x214 nop (填充，保证 0x21C 对齐)
        "4E71"              # 0x216 nop
        "4E71"              # 0x218 nop
        "4E71"              # 0x21A nop
        "10BC005B"          # 0x21C W_5B: move.b #0x5B, (a0)
        "60E4"              # 0x220 bra.s -> 0x206          pc=0x222 -0x1C = 0x206
        "4E71"              # 0x222 nop
        "4E71"              # 0x224 nop
        "10BC00A5"          # 0x226 W_A5: move.b #0xA5, (a0)
        "60DA"              # 0x22A bra.s -> 0x206          pc=0x22C -0x26 = 0x206
    )
    rom[0x200:0x200 + len(code)] = code

    return bytes(rom)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "sramgate.bin"
    data = build()
    with open(out, "wb") as f:
        f.write(data)
    print("WROTE %s %d B  (SRAM header RA @0x1B0, start=0x00200001 end=0x00203FFF ⇒ size 16384)" %
          (out, len(data)))


if __name__ == "__main__":
    main()
