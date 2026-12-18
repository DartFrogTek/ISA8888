/* SPDX-License-Identifier: MIT */
/*
 * vdma8237 - a shadow of the PC's two 8237 DMA controllers.
 *
 * The IT8888 has no 8237 of its own.  A driver (or the DOS tool) catches the
 * guest's writes to the legacy DMA ports (00h-0Fh, C0h-DFh and the page
 * registers 81h-8Bh), feeds them to this shadow, and when a channel is ready
 * reads back one request (address, byte count, direction) to program the
 * IT8888's distributed DMA from.
 *
 * Pure logic: no I/O, no allocation, no floating point, no globals.  Builds
 * as kernel code and as 16-bit real-mode DOS (Open Watcom).
 *
 * Channels 0-3 are the 8-bit controller, 5-7 the 16-bit one (addresses and
 * counts in words).  Channel 4 is the cascade and never a request.
 */
#ifndef ISA8888_VDMA8237_H
#define ISA8888_VDMA8237_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Mode register (8237 port 0Bh / D6h) fields. */
#define ISA8888_DMA_MODE_CHANNEL_MASK  0x03u
#define ISA8888_DMA_MODE_TRANSFER_MASK 0x0Cu
#define ISA8888_DMA_MODE_AUTO_INIT     0x10u
#define ISA8888_DMA_MODE_ADDRESS_DEC   0x20u
#define ISA8888_DMA_MODE_TYPE_MASK     0xC0u
#define ISA8888_DMA_TRANSFER_VERIFY    0x00u
#define ISA8888_DMA_TRANSFER_WRITE     0x04u /* card -> memory */
#define ISA8888_DMA_TRANSFER_READ      0x08u /* memory -> card */

/* Direction of a request.  Same values as IT8888_DIR_* in the Windows
   driver's public.h, so a driver can pass them through unchanged. */
#define ISA8888_DMA_DIR_VERIFY     0u
#define ISA8888_DMA_DIR_ISA_TO_RAM 1u
#define ISA8888_DMA_DIR_RAM_TO_ISA 2u

/* isa8888_vdma_out() results. */
#define ISA8888_VDMA_OK          0
#define ISA8888_VDMA_RESET       1  /* the write was a master clear (0Dh / DAh) */
#define ISA8888_VDMA_BAD_PORT   (-1) /* not an 8237 or page register port */

typedef struct isa8888_vdma_channel {
  uint16_t base_addr;
  uint16_t cur_addr;
  uint16_t base_count;
  uint16_t cur_count;
  uint8_t page;
  uint8_t mode;
  uint8_t masked;
  uint8_t terminal_count;
} isa8888_vdma_channel;

typedef struct isa8888_vdma {
  isa8888_vdma_channel ch[8];
  uint8_t command0, command1;
  uint8_t status0, status1;
  uint8_t mask0, mask1;
  uint8_t flipflop0, flipflop1;
} isa8888_vdma;

/* What one channel asks for, read from the shadow. */
typedef struct isa8888_vdma_request {
  uint8_t channel;
  uint8_t mode;
  uint8_t direction;     /* ISA8888_DMA_DIR_* */
  uint8_t masked;
  uint8_t is16bit;
  uint32_t legacy_addr;  /* physical byte address the guest programmed */
  uint32_t byte_count;   /* bytes, count register + 1 (words x 2 on 5-7) */
} isa8888_vdma_request;

/* Power-on state: every channel masked, flip-flops cleared. */
void isa8888_vdma_reset(isa8888_vdma *s);

/* A guest write.  Returns ISA8888_VDMA_OK, ISA8888_VDMA_RESET (a master
   clear: the shadow was reset) or ISA8888_VDMA_BAD_PORT (state unchanged). */
int isa8888_vdma_out(isa8888_vdma *s, uint16_t port, uint8_t value);

/* A guest read.  Ports the shadow does not model read FFh.  Reading a status
   register (08h / D0h) clears it, as on the real chip. */
uint8_t isa8888_vdma_in(isa8888_vdma *s, uint16_t port);

/* Per-channel views.  `ch` above 7 gives 0 / ISA8888_DMA_DIR_VERIFY. */
uint32_t isa8888_vdma_legacy_addr(const isa8888_vdma *s, unsigned ch);
uint32_t isa8888_vdma_byte_count(const isa8888_vdma *s, unsigned ch);
uint8_t isa8888_vdma_direction(const isa8888_vdma *s, unsigned ch);

/* The request a channel describes.  Returns 0, or -1 for channel 4 or a
   channel above 7 (`req` then untouched). */
int isa8888_vdma_request_for(const isa8888_vdma *s, unsigned ch, isa8888_vdma_request *req);

#ifdef __cplusplus
}
#endif
#endif
