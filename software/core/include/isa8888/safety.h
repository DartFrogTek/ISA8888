/* SPDX-License-Identifier: MIT */
/*
 * safety - the IT8888 hang rules as decisions, with no I/O and no clock.
 *
 * Two rules learned on hardware (Part E, 2026-12-13/14):
 *
 * Rule 6: after a write to the card, read the card once, then wait a gap
 *   (default 10 ms) before any config cycle or DDMA call.  Config and DDMA
 *   calls right after a card write froze the PC.  The caller tells this code
 *   about each port access (isa8888_rule6_note) and asks before each guarded
 *   call (isa8888_rule6_check).  Time stays with the caller: it starts its
 *   gap clock when note returns 1 and passes "is the gap still running" to
 *   check, so no clock or 64-bit math is needed here.
 *
 * Slow access: every IT8888 access is timed.  One that takes slow_us or
 *   longer (default 20 ms) means the bridge is going wrong.  In mode RECORD
 *   it is counted; in mode LATCH it also sets a latch that stops every later
 *   access until it is cleared (recovery is a power-off).  The config read
 *   just before a DDMA window burst is the gate: when it is slow (in LATCH)
 *   the burst is not sent.
 *
 * Pure logic: no I/O, no allocation, no floating point, no globals, no 64-bit
 * math.  Builds as kernel code and as 16-bit real-mode DOS (Open Watcom).
 */
#ifndef ISA8888_SAFETY_H
#define ISA8888_SAFETY_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Modes and limits: the same values as the Windows driver's public.h
   (IT8888_RULE6_*, IT8888_SLOW_*), so they pass through unchanged. */
#define ISA8888_RULE6_OFF    0u
#define ISA8888_RULE6_COUNT  1u /* default: count violations, refuse nothing */
#define ISA8888_RULE6_REFUSE 2u
#define ISA8888_SLOW_RECORD  0u /* default: time and count, refuse nothing */
#define ISA8888_SLOW_LATCH   1u
#define ISA8888_RULE6_GAP_US_DEFAULT  10000ul
#define ISA8888_RULE6_GAP_US_MAX     100000ul
#define ISA8888_SLOW_US_DEFAULT       20000ul
#define ISA8888_SLOW_US_MIN            1000ul
#define ISA8888_SLOW_US_MAX          100000ul

/* The IT8888's own DDMA windows, where it8888vdma places them: alias + 380h
   to alias + 3FFh.  A write there is not a card write and a read there is not
   a guard read.  The alias is the 4 KB block of host I/O the bridges forward
   to the IT8888: 8000h by default; another block (A000h on the DL380 Gen10,
   2026-12-18) where the root bus above the slot owns no 8000-8FFF.  FIRST/LAST
   are the default placement; ISA8888_IS_DDMA_REG holds for every alias. */
#define ISA8888_ALIAS_DEFAULT      0x8000u
#define ISA8888_DDMA_WINDOWS_FIRST 0x8380u
#define ISA8888_DDMA_WINDOWS_LAST  0x83FFu
#ifndef ISA8888_IS_DDMA_REG
#define ISA8888_IS_DDMA_REG(p) \
  ((unsigned)(p) >= 0x1000u && ((unsigned)(p) & 0x0FFFu) >= 0x380u && ((unsigned)(p) & 0x0FFFu) <= 0x3FFu)
/* a DDMA window base the default init can have written (alias + 380h-3F0h) */
#define ISA8888_IS_DDMA_BASE(b) \
  ((unsigned)(b) >= 0x1000u && ((unsigned)(b) & 0x0FFFu) >= 0x380u && ((unsigned)(b) & 0x0FFFu) <= 0x3F0u)
/* a usable alias: a 4 KB-aligned block above the ISA range */
#define ISA8888_ALIAS_VALID(a) \
  ((unsigned long)(a) >= 0x1000ul && (unsigned long)(a) <= 0xF000ul && ((unsigned long)(a) & 0x0FFFul) == 0)
#endif

typedef struct isa8888_rule6 {
  uint8_t pending;          /* card write, no card read since */
  uint16_t last_write_port;
} isa8888_rule6;

/* isa8888_rule6_check() result bits.  0 = fine. */
#define ISA8888_RULE6_NO_READ   0x01u /* a card write with no card read after it */
#define ISA8888_RULE6_SHORT_GAP 0x02u /* the read came, the gap has not passed */
#define ISA8888_RULE6_REFUSED   0x04u /* mode REFUSE: refuse the call; state kept */
#define ISA8888_RULE6_STOP_GAP  0x08u /* the caller stops its gap clock */

/* isa8888_slow_access() result bits.  0 = not slow. */
#define ISA8888_SLOW_SEEN       0x01u /* count it */
#define ISA8888_SLOW_LATCH_NOW  0x02u /* the latch was off: set it, count a latch */

/* isa8888_slow_gate() results. */
#define ISA8888_GATE_GO         0 /* send the burst */
#define ISA8888_GATE_GO_SLOW    1 /* slow, mode RECORD: count a gate stop, send anyway */
#define ISA8888_GATE_STOP_SLOW  2 /* slow, mode LATCH: count a gate stop, do not send */

/* isa8888_safety_check_set() flags: the same bits as the driver's
   IT8888_SAFETY_SET_* / CLEAR_*. */
#define ISA8888_SAFETY_SET_RULE6_MODE 0x01u
#define ISA8888_SAFETY_SET_RULE6_GAP  0x02u
#define ISA8888_SAFETY_SET_SLOW_MODE  0x04u
#define ISA8888_SAFETY_SET_SLOW_US    0x08u
#define ISA8888_SAFETY_CLEAR_LATCH    0x10u
#define ISA8888_SAFETY_CLEAR_COUNTS   0x20u
#define ISA8888_SAFETY_SET_ALL        0x3Fu

#define ISA8888_SAFETY_OK             0
#define ISA8888_SAFETY_INVALID      (-1)
#define ISA8888_SAFETY_NOT_SUPPORTED (-2)

/* 0 for a port in the IT8888's own DDMA windows, 1 for the card. */
int isa8888_is_card_port(uint16_t port);

void isa8888_rule6_reset(isa8888_rule6 *r);

/* After each port access.  A card write sets pending; a card read with a
   write pending clears it and returns 1: start the gap clock now. */
int isa8888_rule6_note(isa8888_rule6 *r, uint16_t port, int write);

/* Before a guarded call (the caller decides which calls are guarded; mode
   OFF passes everything).  gap_running: the caller's gap clock was started
   and has not reached the gap.  Mode COUNT clears pending (and returns
   STOP_GAP) so one missing guard is counted once; mode REFUSE keeps the
   state, so the client still has to do the read and the gap. */
unsigned isa8888_rule6_check(isa8888_rule6 *r, uint32_t mode, int gap_running);

/* One timed access took us microseconds. */
unsigned isa8888_slow_access(uint32_t us, uint32_t slow_us, uint32_t mode,
                             int latched);

/* The gate read before a DDMA window burst took us microseconds. */
int isa8888_slow_gate(uint32_t us, uint32_t slow_us, uint32_t mode);

/* Checks a change of modes and limits.  have_rule6 / have_slow: whether the
   build has those rules at all (NOT_SUPPORTED for a setting of one it does
   not have). */
int isa8888_safety_check_set(uint32_t flags, uint32_t rule6_mode,
                             uint32_t rule6_gap_us, uint32_t slow_mode,
                             uint32_t slow_us, int have_rule6, int have_slow);

#ifdef __cplusplus
}
#endif

#endif
