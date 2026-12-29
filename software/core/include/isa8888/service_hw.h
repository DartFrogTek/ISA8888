/* SPDX-License-Identifier: MIT */
/*
 * The service contract (isa8888_backend, cards/isa8888_bridge.h) run
 * straight on the hardware through the platform contract (platform.h), with
 * the hw/ code: no driver, no IOCTLs.  For DOS now and Linux later.
 *
 * Each backend call makes the same bus cycles, in the same order, as the
 * proven Windows path for that call: backends/win32 (with its rule 6 guard
 * and finish/arm gates) plus it8888vdma.sys with its default switches
 * (config settle read before every DDMA-window burst and every config
 * access, mask 04h at finish, channel allow mask 0Ah, slow accesses
 * recorded, not latched).  The Windows driver itself is unchanged.
 *
 * With a platform that has dma_read, also the floppy's two calls
 * (ddma_arm_read, ddma_arm_write: channel 2, any buffer offset), as
 * backends/win32 arm_fdc makes them.
 *
 * Single threaded: no locks, no watchdog thread.  The transfer watchdog is
 * isa8888_svc_poll(), which the owner calls every few milliseconds while a
 * transfer is armed (Windows: a thread every 5 ms), from its main loop or a
 * timer that does not interrupt a backend call.
 *
 * 16-bit Open Watcom builds it; 64-bit math only where the backend contract
 * has 64-bit times (now_us, the arm deadline).
 */
#ifndef ISA8888_SERVICE_HW_H
#define ISA8888_SERVICE_HW_H

#include "platform.h"
#include "../../cards/isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_SVC_VERSION 0x0001u /* 0.1, as the contracts */

typedef struct isa8888_svc_opts {
  /* Run the default init at open: command bits, then config 40h-54h
     (it8888_cfg).  The Windows driver does it at its start; do it once per
     boot only (a second init with a bridge I/O window froze the PC). */
  int default_init;
  /* Rule 6 guard (SB: the card's base+0Ch, as isa8888_win32_set_guard).
     0 = off (GUS): then there is no guard read and no timed gate before an
     arm or finish, as on Windows. */
  uint16_t guard_port;
  /* Channels that may be unmasked, bit n = channel n.  0 = 0Ah (1 and 3,
     the rev 00 board).  Channel 4 is never allowed. */
  uint8_t channel_allow;
  /* A guard read or gate read this slow (us) stops all access.  0 = 20000. */
  uint32_t slow_us;
  /* Off-bus wait after a guard read, before the call it guards.  0 = 10000. */
  uint32_t guard_gap_us;
  /* 1 = the first access of slow_us or more stops all access, whatever made
     it (the driver's slow=latch).  Needed behind an ASM1083: there the access
     after a timed-out one freezes the PC. */
  int stop_on_slow;
} isa8888_svc_opts;

typedef struct isa8888_svc_stats {
  uint32_t arms, starts, finishes;
  uint32_t watchdog;       /* finishes the watchdog had to do */
  uint32_t gates;          /* timed config reads before an arm or finish */
  uint32_t guard_reads;    /* rule 6 guard reads (before a call, at close) */
  uint32_t blocks;         /* guard or gate reads that failed or were slow */
  uint32_t accesses;       /* timed bus accesses */
  uint32_t max_us;         /* slowest of them */
  uint16_t max_where;      /* its port, or config offset */
  uint8_t max_kind;        /* ISA8888_SVC_ACC_* */
  uint32_t slow;           /* accesses at or over slow_us (recorded only) */
} isa8888_svc_stats;

#define ISA8888_SVC_ACC_PORT_READ  1u
#define ISA8888_SVC_ACC_PORT_WRITE 2u
#define ISA8888_SVC_ACC_CFG_READ   3u
#define ISA8888_SVC_ACC_CFG_WRITE  4u

typedef struct isa8888_svc {
  isa8888_platform p;
  isa8888_svc_opts o;
  uint16_t ddma_base[8];   /* DDMA window per channel, 0 = none */

  /* The DDMA channel (it8888vdma ctx->Ddma) */
  int armed;
  int read_armed;          /* armed by ddma_arm_read/_write: the finish starts with a gate read */
  uint8_t ch;
  uint16_t base;           /* kept after a finish, as in the driver */
  uint64_t deadline_us;    /* watchdog, 0 = none */
  uint8_t ch16;            /* dma16_open: the 16-bit channel for the ring, 0 = none */
  uint8_t ch16_allow;      /* ... channel_allow before */
  uint32_t ch16_off, ch16_len; /* ... its buffer offset, and the ring's bytes */

  /* Rule 6 guard (backends/win32 g_*) */
  int wpend;               /* the last card access was a write */
  int block;               /* a guard or gate read failed or was slow, or stop_all */
  int buf_known;           /* dma_buf_size answered once */

  /* The last finish */
  uint32_t fin_retries, fin_cfg54, fin_cmdstat;

  /* now_us from the 32-bit clock */
  uint32_t t_last;
  uint32_t t_high;

  isa8888_svc_stats st;
} isa8888_svc;

/* Results of isa8888_svc_open(). */
#define ISA8888_SVC_OK         0
#define ISA8888_SVC_BAD_ARG   (-1) /* a required platform function is missing */
#define ISA8888_SVC_NO_ANSWER (-2) /* the IT8888 reads all ones */
#define ISA8888_SVC_CFG_FAIL  (-3) /* a config access failed */

/* Copies the platform and options, runs the default init if asked, then
   reads the DDMA window bases (config 40h-4Ch).  Touches nothing else. */
int isa8888_svc_open(isa8888_svc *s, const isa8888_platform *p,
                     const isa8888_svc_opts *o);

/* Fills `be` with this service (be->ctx = s).  DDMA entries are left NULL
   when the platform has no DMA buffer. */
void isa8888_svc_backend(isa8888_svc *s, isa8888_backend *be);

/* The watchdog: finishes a transfer left armed past its deadline. */
void isa8888_svc_poll(isa8888_svc *s);

/* As isa8888_win32_close: finish a transfer still armed, then the rule 6
   guard read if a card write is the last access.  The service can be
   opened again afterwards. */
void isa8888_svc_close(isa8888_svc *s);

#ifdef __cplusplus
}
#endif

#endif
