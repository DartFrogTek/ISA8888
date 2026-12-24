/* SPDX-License-Identifier: MIT */
/*
 * The platform contract (0.1): what hardware code in core needs from the
 * machine when it touches the IT8888 itself, with no driver between: port
 * I/O, the IT8888's config space, a microsecond clock and a DMA buffer.
 *
 * Filled in by whoever runs on bare hardware: a DOS program (in/out,
 * CF8h/CFCh or the PCI BIOS, a conventional-memory buffer) or later Linux
 * (ioperm or /dev/port, sysfs config, a buffer from a small helper module).
 * hw/service_hw.c builds the service contract (isa8888_backend) on top of
 * it.  Every function returns 0 on success.
 *
 * Builds as 16-bit Open Watcom code: no 64-bit types here.
 */
#ifndef ISA8888_PLATFORM_H
#define ISA8888_PLATFORM_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_platform {
  void *ctx;

  /* Port I/O, any port.  The 16- and 32-bit forms are optional (NULL): the
     backend then leaves its own 16/32-bit entries empty and the card code
     falls back to byte accesses. */
  int (*io_read8)(void *ctx, uint16_t port, uint8_t *val);
  int (*io_write8)(void *ctx, uint16_t port, uint8_t val);
  int (*io_read16)(void *ctx, uint16_t port, uint16_t *val);
  int (*io_write16)(void *ctx, uint16_t port, uint16_t val);
  int (*io_write32)(void *ctx, uint16_t port, uint32_t val);

  /* The IT8888's own config space (bus 3, device 8 behind the IT8893 on
     the owner's PC).  width 1, 2 or 4; off aligned to width.  No settle
     read of its own: service_hw adds the 00h read the driver does. */
  int (*cfg_read)(void *ctx, uint8_t off, uint8_t width, uint32_t *val);
  int (*cfg_write)(void *ctx, uint8_t off, uint8_t width, uint32_t val);

  /* A free-running microsecond clock.  It may wrap at 2^32 (71 minutes);
     service_hw must then be called at least once per half wrap (35
     minutes; any backend call, or isa8888_svc_poll).  A read that is lower
     than the one before by less than half the range is taken as a glitch
     and the earlier time is kept. */
  uint32_t (*ticks_us)(void *ctx);
  /* Optional: wait this long (busy wait is fine).  NULL: service_hw spins
     on ticks_us. */
  void (*delay_us)(void *ctx, uint32_t us);
  /* Optional: wait this long, may give the CPU away.  NULL: delay_us. */
  void (*sleep_ms)(void *ctx, uint32_t ms);

  /* The DMA buffer: physically contiguous, below 16 MiB, not crossing a
     64 KiB boundary (the 8237 address counter is 16 bits).  Each transfer
     fits in it; the bridge's card code wants 64 KiB.  dma_size 0 = none
     (DDMA off). */
  uint32_t dma_size;
  uint32_t dma_phys;
  int (*dma_write)(void *ctx, uint32_t off, const uint8_t *data, uint32_t n);
  /* Optional: copy out of the buffer, for data that comes from a card (a
     floppy read).  NULL: no ISA->RAM transfers. */
  int (*dma_read)(void *ctx, uint32_t off, uint8_t *data, uint32_t n);
} isa8888_platform;

#ifdef __cplusplus
}
#endif

#endif
