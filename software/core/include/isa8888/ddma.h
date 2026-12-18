/* SPDX-License-Identifier: MIT */
/*
 * ddma - the IT8888's distributed DMA (DDMA) slave registers, with no I/O.
 *
 * The IT8888 has no 8237.  Each DMA channel gets a 16-byte I/O window (its
 * base is set in config 40h-4Ch) that looks like one normalized 8237 channel.
 * A driver arms a transfer by writing that window: address, count, command,
 * mode, then the mask.  This file builds those writes (as a list the caller
 * sends, in order) and checks requests; the caller does the port I/O, the
 * locking and the timing.
 *
 * Hang rules this code keeps (see safety.h for the rest):
 *   - Finish is mask, then master clear, and nothing else.  After terminal
 *     count the IT8888 can stop answering its window and its config space;
 *     a read then can freeze the PC, posted writes still get through, and a
 *     master clear brings it back (2026-12-01).
 *   - Never read the window of a channel that is armed and not finished
 *     (isa8888_ddma_window_read_blocked).
 *   - Unmask only channels whose DREQ has a source on the board
 *     (isa8888_ddma_unmask_allowed): a floating DREQ froze the bus.
 *
 * Pure logic: no I/O, no allocation, no floating point, no globals, no 64-bit
 * math.  Builds as kernel code and as 16-bit real-mode DOS (Open Watcom).
 */
#ifndef ISA8888_DDMA_H
#define ISA8888_DDMA_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Window register offsets. */
#define ISA8888_DDMA_REG_ADDR0     0x0u /* address bits 7:0 */
#define ISA8888_DDMA_REG_ADDR1     0x1u /* 15:8 */
#define ISA8888_DDMA_REG_ADDR2     0x2u /* 23:16 (the page) */
#define ISA8888_DDMA_REG_ADDR3     0x3u /* 31:24 (needs the window's extended-address bit) */
#define ISA8888_DDMA_REG_COUNT0    0x4u /* count - 1, bits 7:0 */
#define ISA8888_DDMA_REG_COUNT1    0x5u /* 15:8 */
#define ISA8888_DDMA_REG_COMMAND   0x8u /* write: command; read: status */
#define ISA8888_DDMA_REG_REQUEST   0x9u
#define ISA8888_DDMA_REG_MODE      0xBu
#define ISA8888_DDMA_REG_MASTERCLR 0xDu
#define ISA8888_DDMA_REG_MASK      0xFu /* single-channel mask */
#define ISA8888_DDMA_WINDOW_SIZE   16u

/* Command byte.  00h for both directions.  In the 8237, command bit 2 is
   "controller disable": the 04h the drivers once wrote for ISA->RAM let the
   first floppy DDMA read move 1-2 bytes and stop (2026-12-14). */
#define ISA8888_DDMA_COMMAND_NORMAL 0x00u

/* Mask register values.  The datasheet (IT8888G p.39) says a write to +Fh
   reaches the 8237 mask register "w/ shifting data bit<0> to bit<2>", so bit 0
   is the mask bit.  The drivers have always written 04h to mask, which by
   that reading UNMASKS; the master clear right after it masks every channel
   anyway.  01h is the datasheet value, not yet run on hardware. */
#define ISA8888_DDMA_MASK_CLEAR      0x00u
#define ISA8888_DDMA_MASK_SET_LEGACY 0x04u
#define ISA8888_DDMA_MASK_SET        0x01u

/* Mode byte bits (same as the 8237 mode register). */
#define ISA8888_DDMA_MODE_WRITE      0x04u /* card -> memory (ISA->RAM) */
#define ISA8888_DDMA_MODE_READ       0x08u /* memory -> card (RAM->ISA) */
#define ISA8888_DDMA_MODE_AUTO_INIT  0x10u
#define ISA8888_DDMA_MODE_SINGLE     0x40u

/* Directions: the same values as ISA8888_DMA_DIR_* (vdma8237.h) and the
   Windows driver's IT8888_DIR_*. */
#define ISA8888_DDMA_DIR_VERIFY     0u
#define ISA8888_DDMA_DIR_ISA_TO_RAM 1u
#define ISA8888_DDMA_DIR_RAM_TO_ISA 2u

#define ISA8888_DDMA_MAX_COUNT      0x10000ul    /* bytes in one arm */
#define ISA8888_DDMA_ISA_LIMIT      0x01000000ul /* 16 MiB: above needs ADDR3 */

/* Config 40h-4Ch hold two channels each, one 16-bit half per channel:
   bits 15:4 the window base A15:4, bit 3 extended A31:24, bit 0 enable. */
#define ISA8888_DDMA_CFG_ENABLE    0x0001u
#define ISA8888_DDMA_CFG_EXTADDR   0x0008u
#define ISA8888_DDMA_CFG_BASEMASK  0xFFF0u

/* After a finish that answered: config 54h retry and discard overflow are
   write-1-to-clear bits.  Write them back so a retry storm during the
   transfer does not leave sticky state. */
#define ISA8888_CFG54_W1C_OVERFLOW 0x00004040ul
/* A config read of all ones: the IT8888 is not answering (yet). */
#define ISA8888_CFG_NO_ANSWER      0xFFFFFFFFul

/* isa8888_ddma_check_request() results. */
#define ISA8888_DDMA_OK              0
#define ISA8888_DDMA_BAD_CHANNEL    (-1) /* > 7, or 4 (the cascade) */
#define ISA8888_DDMA_BAD_DIRECTION  (-2)
#define ISA8888_DDMA_BAD_COUNT      (-3) /* 0, or > 64 KiB */
#define ISA8888_DDMA_BAD_RANGE      (-4) /* not inside the buffer */
#define ISA8888_DDMA_BAD_ADDRESS    (-5) /* above 16 MiB without allow_32bit */

/* isa8888_ddma_plan_arm() flags.  The write order is
     [mask] [master clear] [command if COMMAND_FIRST]
     addr0-3 count0-1 [command if not COMMAND_FIRST] mode [unmask]
   it8888vdma and the DOS tool use MASTER_CLEAR and UNMASK as the caller asks;
   dftfdc uses all four. */
#define ISA8888_DDMA_ARM_PRE_MASK      0x01u /* mask (mask_value) first */
#define ISA8888_DDMA_ARM_MASTER_CLEAR  0x02u
#define ISA8888_DDMA_ARM_COMMAND_FIRST 0x04u
#define ISA8888_DDMA_ARM_UNMASK        0x08u /* unmask last: the transfer can start */

typedef struct isa8888_ddma_write {
  uint8_t offset; /* ISA8888_DDMA_REG_* */
  uint8_t value;
} isa8888_ddma_write;

#define ISA8888_DDMA_PLAN_MAX 12

/* Window writes, to send in order.  Stop at the first one that fails. */
typedef struct isa8888_ddma_plan {
  uint8_t count;
  isa8888_ddma_write w[ISA8888_DDMA_PLAN_MAX];
} isa8888_ddma_plan;

typedef struct isa8888_ddma_arm {
  uint32_t address;    /* bus address of the first byte */
  uint32_t count;      /* bytes, 1..ISA8888_DDMA_MAX_COUNT */
  uint8_t command;     /* normally ISA8888_DDMA_COMMAND_NORMAL */
  uint8_t mode;        /* isa8888_ddma_mode() */
  uint8_t flags;       /* ISA8888_DDMA_ARM_* */
  uint8_t mask_value;  /* for ARM_PRE_MASK */
} isa8888_ddma_arm;

/* 1 for channels 0-3 and 5-7. */
int isa8888_ddma_channel_valid(uint32_t channel);

/* Mode byte: channel bits, transfer type from the direction, single mode,
   and auto-initialize at terminal count when auto_init is set. */
uint8_t isa8888_ddma_mode(uint8_t channel, uint8_t direction, int auto_init);

/* Checks one arm request before anything touches hardware: channel,
   direction (0-2), count (1..64 KiB) and that offset..offset+count-1 lies in
   a buffer of buffer_size bytes.  ISA8888_DDMA_OK or a negative code. */
int isa8888_ddma_check_request(uint32_t channel, uint32_t direction,
                               uint32_t count, uint32_t offset,
                               uint32_t buffer_size);

/* The bus address (32 bits; the caller refuses anything above 4 GiB first):
   below 16 MiB unless allow_32bit.  ISA8888_DDMA_OK or BAD_ADDRESS. */
int isa8888_ddma_check_address(uint32_t address, int allow_32bit);

/* The arm writes for one transfer. */
void isa8888_ddma_plan_arm(isa8888_ddma_plan *p, const isa8888_ddma_arm *a);

/* The finish writes: mask (mask_value), then master clear.  Posted writes
   only, no reads: safe right after terminal count. */
void isa8888_ddma_plan_finish(isa8888_ddma_plan *p, uint8_t mask_value);

/* One channel's 16-bit half of config 40h-4Ch for a window at io_base,
   enabled, with the extended-address bit when the buffer is at or above
   16 MiB. */
uint16_t isa8888_ddma_window_cfg(uint16_t io_base, uint32_t address);

/* No reads of a live channel's window: 1 when channel is armed and not yet
   finished. */
int isa8888_ddma_window_read_blocked(int armed, uint8_t armed_channel,
                                     uint8_t channel);

/* May this channel be unmasked?  allow_mask bit n = channel n has a DREQ
   source on the board.  Channel 4 is never allowed. */
int isa8888_ddma_unmask_allowed(uint32_t allow_mask, uint8_t channel);

#ifdef __cplusplus
}
#endif

#endif
