/* SPDX-License-Identifier: MIT */
/*
 * it8888_cfg - IT8888 and PCI bridge config space values, with no I/O.
 *
 * What the drivers write into config space to bring the IT8888 up: the PCI
 * command bits, the default DDMA windows and control registers (40h-54h),
 * positive I/O decode windows (58h-6Ch) that pass a PCI I/O range to ISA, and
 * the I/O window of an upstream PCI-PCI bridge (1Ch/1Dh/30h/32h) so that range
 * reaches the IT8888 at all.  This file builds the values and the order to
 * write them in; the caller does the config cycles, the locking and the
 * timing.
 *
 * Pure logic: no I/O, no allocation, no floating point, no globals, no 64-bit
 * math.  Builds as kernel code and as 16-bit real-mode DOS (Open Watcom).
 */
#ifndef ISA8888_IT8888_CFG_H
#define ISA8888_IT8888_CFG_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_IT8888_VENDOR 0x1283u
#define ISA8888_IT8888_DEVICE 0x8888u

/* PCI command register (04h, 16 bits). */
#define ISA8888_PCI_CFG_COMMAND     0x04u
#define ISA8888_PCI_COMMAND_IO      0x0001u
#define ISA8888_PCI_COMMAND_MEMORY  0x0002u
#define ISA8888_PCI_COMMAND_MASTER  0x0004u
#define ISA8888_PCI_NO_ANSWER16     0xFFFFu /* a 16-bit read of all ones */

/* IT8888 registers. */
#define ISA8888_CFG_DDMA_CH01  0x40u /* DDMA windows, two channels each */
#define ISA8888_CFG_DDMA_CH23  0x44u
#define ISA8888_CFG_DDMA_CH45  0x48u
#define ISA8888_CFG_DDMA_CH67  0x4Cu
#define ISA8888_CFG_50         0x50u
#define ISA8888_CFG_54         0x54u
#define ISA8888_CFG_POS_IO0    0x58u /* positive I/O decode windows 0-5 */
#define ISA8888_CFG_POS_IO1    0x5Cu
#define ISA8888_CFG_POS_IO2    0x60u
#define ISA8888_CFG_POS_IO3    0x64u
#define ISA8888_CFG_POS_IO4    0x68u
#define ISA8888_CFG_POS_IO5    0x6Cu

/* The default init: DDMA windows for channels 0-3 and 5-7 at 8380h-83F0h
   (the low bits of each half are its enable/decode bits; the window base is
   the half & FFF0h), then 50h and 54h.  Recovered from ITE's defaults; the
   values it8888vdma and the DOS tool have always written. */
#define ISA8888_CFG_DEFAULT_COUNT 6

typedef struct isa8888_cfg_write {
  uint8_t offset;
  uint8_t width;   /* 1, 2 or 4 bytes */
  uint32_t value;
} isa8888_cfg_write;

/* The six default writes, in order.  Returns ISA8888_CFG_DEFAULT_COUNT. */
int isa8888_cfg_default_init(isa8888_cfg_write *out);
/* The same with the DDMA windows in another 4 KB alias block (alias + 380h-
   3F0h; A000h gives A381h, A391h, ...).  An alias that is not 4 KB aligned
   and at least 1000h gives the default 8000h. */
int isa8888_cfg_default_init_at(isa8888_cfg_write *out, uint16_t alias);

/* Command register with I/O, memory and bus master on.  Returns 0 and
   leaves *out alone when cmd is all ones (the device did not answer: never
   write all ones back), else 1. */
int isa8888_cfg_command_enable(uint16_t cmd, uint16_t *out);

/* The DDMA window base of a channel from its config dword (40h for 0/1,
   44h for 2/3, ...): the channel's 16-bit half & FFF0h, 0 = no window. */
uint16_t isa8888_cfg_ddma_base(uint32_t cfg_dword, uint8_t channel);
/* The config register that holds a channel's window. */
uint8_t isa8888_cfg_ddma_reg(uint8_t channel);

/* Positive I/O decode window (58h-6Ch):
     bit 31     enable
     bits 30:29 speed (3 = fast, the value used everywhere so far)
     bit 28     alias: compare ignores A15:10, so the window also answers at
                a high alias such as 83F0h for 3F0h
     bits 26:24 size: 2^n ports, 128 (7) at most; bit 27 reads 0
     bits 15:0  base port */
#define ISA8888_POS_IO_ENABLE    0x80000000ul
#define ISA8888_POS_IO_SPEED_FAST 3u
#define ISA8888_POS_IO_ALIAS     0x10000000ul
/* 0 (window off) for a size the chip has not. */
uint32_t isa8888_cfg_pos_decode(uint16_t base, uint8_t size_log2, uint8_t speed,
                                int alias);

/* 1 when value (a 58h-6Ch register as read) is that window, enabled, with a
   positive decode speed (slow, medium or fast: behind an ASM1083 the drivers
   write fast windows as slow) and no alias bit.  Speed 0 (subtractive) is
   not a positive window. */
#define ISA8888_POS_IO_SPEED_MASK 0x60000000ul
int isa8888_cfg_pos_matches(uint32_t value, uint16_t base, uint8_t size_log2);
/* The same for a window that may be larger: 1 when it covers `len` ports from
   `base` on. */
int isa8888_cfg_pos_covers(uint32_t value, uint16_t base, uint32_t len);

/* Positive memory decode window (70h-7Ch), for cards with memory or a BIOS on
   the ISA bus:
     bit 31     enable
     bits 30:29 speed, as for the I/O windows (use 1 = slow behind an ASM1083)
     bits 26:24 size: 16 KB << n (0 = 16 KB ... 7 = 2 MB)
     bits 23:16 A31:24
     bits 15:6  A23:14
   The IT8888 leaves A31:24 out on the ISA side, so a window at D00A0000h is
   ISA 0A0000h: a PCI address of its own, clear of the PC's VGA at A0000h. */
#define ISA8888_CFG_POS_MEM0   0x70u
#define ISA8888_CFG_POS_MEM1   0x74u
#define ISA8888_CFG_POS_MEM2   0x78u
#define ISA8888_CFG_POS_MEM3   0x7Cu
#define ISA8888_POS_MEM_ENABLE 0x80000000ul
#define ISA8888_POS_MEM_SPEED_SLOW 1u
/* The register value for a window at `base` of 2^size_log2 bytes (14..21).
   0 = not possible: another size, or base not a multiple of it. */
uint32_t isa8888_cfg_mem_decode(uint32_t base, uint8_t size_log2, uint8_t speed);
/* A 70h-7Ch register as read: 1 = enabled, with its first and last address. */
int isa8888_cfg_mem_window(uint32_t value, uint32_t *base, uint32_t *limit);

/* The first MB of the ISA bus sits at a 16 MB boundary on the PCI side: one
   window of 1 MB.  Bridges pass memory in 1 MB steps, so it costs the least
   PCI space possible.  1 = host is such a boundary (never 0: the PC's own
   first MB). */
#define ISA8888_MEM_BLOCK 0x00100000ul
int isa8888_cfg_mem_host_valid(uint32_t host);

/* The other way (2026-12-30), for 8-bit cards: their strobes SMEMR#/SMEMW# are
   outputs of the IT8888 only for PCI addresses below 1 MB, so the window sits
   at the ISA address itself.  Only for a part of C0000h-DFFFFh that the PC
   passes to its slots.  1 = first..last is in there, in 16 KB steps. */
#define ISA8888_MEM_LOW_FIRST 0x000C0000ul
#define ISA8888_MEM_LOW_LAST  0x000DFFFFul
#define ISA8888_MEM_LOW_STEP  0x4000ul
int isa8888_cfg_mem_low_valid(uint32_t first, uint32_t last);
/* The register value of the smallest window that covers it; 0 = not valid. */
uint32_t isa8888_cfg_mem_low_decode(uint32_t first, uint32_t last, uint8_t speed);

/* PCI-PCI bridge memory window (20h, 32 bits: base A31:20 in bits 15:4, limit
   A31:20 in bits 31:20). */
#define ISA8888_BRIDGE_MEM 0x20u
/* 1 when base..limit is a valid window: 1 MB steps, not from 0. */
int isa8888_cfg_memwin_valid(uint32_t base, uint32_t limit);
uint32_t isa8888_cfg_bridge_memwin(uint32_t base, uint32_t limit);

/* PCI-PCI bridge I/O window (type 1 header). */
#define ISA8888_BRIDGE_IO_BASE        0x1Cu /* 8 bits: A15:12 in bits 7:4 */
#define ISA8888_BRIDGE_IO_LIMIT       0x1Du
#define ISA8888_BRIDGE_IO_BASE_UPPER  0x30u /* 16 bits: A31:16 */
#define ISA8888_BRIDGE_IO_LIMIT_UPPER 0x32u

/* isa8888_cfg_bridge_iowin() orders. */
#define ISA8888_IOWIN_ORDER_SAFE   0 /* I/O off, upper, base/limit, I/O on (it8888vdma, DOS) */
#define ISA8888_IOWIN_ORDER_DIRECT 1 /* I/O on, base/limit, upper (dftfdc) */

#define ISA8888_IOWIN_MAX_WRITES 6

typedef struct isa8888_iowin {
  uint8_t io_base, io_limit;
  uint16_t io_base_upper, io_limit_upper;
  uint16_t new_command;
  uint8_t count;
  isa8888_cfg_write w[ISA8888_IOWIN_MAX_WRITES];
} isa8888_iowin;

/* 1 when base..limit is a valid bridge I/O window: base on a 4 KiB boundary,
   limit ending one (xFFFh), base <= limit, both <= FFFFh. */
int isa8888_cfg_iowin_valid(uint32_t base, uint32_t limit);

/* The window's register values and writes, given the bridge's command
   register as read.  Returns 0 (nothing filled) for an invalid window. */
int isa8888_cfg_bridge_iowin(isa8888_iowin *w, uint32_t base, uint32_t limit,
                             uint16_t old_command, int order);

#ifdef __cplusplus
}
#endif

#endif
