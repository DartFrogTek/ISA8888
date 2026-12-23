/* SPDX-License-Identifier: MIT */
/*
 * aspm_auto - when to turn PCIe ASPM off and back on for the link to the card.
 *
 * With ASPM on, the link sleeps between accesses and each 8-bit port access
 * costs about 7 us instead of 3.5 (M93p, DOSBOX_BRIDGE_DESIGN.md "Root port
 * ASPM").  With it off all the time, the CPU may miss its deeper idle states.
 * Automatic mode: ASPM off while the card is in use, back as it was after.
 *
 * Two times, each fast or slow on its own:
 *   busy_ms  how long the card has been in use before ASPM goes off.
 *            0 = before the first access of a burst.
 *   idle_ms  how long the card has been quiet before ASPM comes back on.
 *            This also ends the burst, so busy_ms then counts from zero.
 *
 * A switch is one config write to the root port, so it must also wait for a
 * safe moment.  The caller passes what stands in the way (ISA8888_ASPM_BLOCK_*)
 * and does the write itself.  A live DMA channel counts as use of the card.
 *
 * Pure logic: no I/O, no clock (the caller passes a 32-bit millisecond count
 * that may wrap), no allocation, no globals, no 64-bit math.  Builds as kernel
 * code and as 16-bit real-mode DOS.  The caller serialises the calls.
 */
#ifndef ISA8888_ASPM_AUTO_H
#define ISA8888_ASPM_AUTO_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_ASPM_BUSY_MS_DEFAULT 0ul
#define ISA8888_ASPM_IDLE_MS_DEFAULT 1000ul
#define ISA8888_ASPM_BUSY_MS_MAX     600000ul
#define ISA8888_ASPM_IDLE_MS_MIN     1ul
#define ISA8888_ASPM_IDLE_MS_MAX     600000ul
#define ISA8888_ASPM_RETRY_MS        20ul   /* look again while something passing blocks a switch */

/* Why a switch has to wait. */
#define ISA8888_ASPM_BLOCK_DMA   1u /* a DMA channel is live */
#define ISA8888_ASPM_BLOCK_WRITE 2u /* rule 6: a card write with no card read after it */
#define ISA8888_ASPM_BLOCK_GAP   4u /* rule 6: the gap after that read still runs */
#define ISA8888_ASPM_BLOCK_STOP  8u /* slow stop latched, or an abandoned channel */

typedef struct isa8888_aspm_auto {
  uint8_t enabled;
  uint8_t held;          /* ASPM is off and has to be put back */
  uint8_t burst;         /* the card is in use */
  uint8_t failed;        /* a switch did not take: automatic mode gave up */
  uint32_t busy_ms, idle_ms;
  uint32_t start, last;  /* of the burst; ms */
  uint32_t wait_dma, wait_write, wait_gap, wait_stop;  /* times a due switch had to wait */
} isa8888_aspm_auto;

/* 1 = both times are in range. */
int isa8888_aspm_times_ok(uint32_t busy_ms, uint32_t idle_ms);

/* Starts automatic mode, or changes its times.  is_off: ASPM is known to be off
   now; it then comes on after the first quiet spell.  Counters are kept. */
void isa8888_aspm_enable(isa8888_aspm_auto *a, uint32_t busy_ms, uint32_t idle_ms,
                         int is_off, uint32_t now);

/* Stops it.  If ASPM is held off, the next tick (or the first one with
   nothing in the way) still asks for it to be put back. */
void isa8888_aspm_disable(isa8888_aspm_auto *a);

/* 1 = the caller has to report accesses and ticks. */
int isa8888_aspm_active(const isa8888_aspm_auto *a);

/* Just before the card is used.  1 = turn ASPM off now, then call did_off. */
int isa8888_aspm_use(isa8888_aspm_auto *a, uint32_t now, unsigned block);

/* Just after the card was used: the quiet time counts from here. */
void isa8888_aspm_used(isa8888_aspm_auto *a, uint32_t now);

/* From a timer.  in_use: the card is being used right now.  1 = put ASPM back
   now, then call did_on.  *next_ms = when to look again; 0 = not before the
   card is used again. */
int isa8888_aspm_tick(isa8888_aspm_auto *a, uint32_t now, int in_use, unsigned block,
                      uint32_t *next_ms);

/* The result of the switch.  ok = 0 stops automatic mode (failed = 1). */
void isa8888_aspm_did_off(isa8888_aspm_auto *a, int ok);
void isa8888_aspm_did_on(isa8888_aspm_auto *a, int ok);

#ifdef __cplusplus
}
#endif

#endif
