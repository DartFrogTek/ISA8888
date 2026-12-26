/* SPDX-License-Identifier: MIT */
/*
 * isa8888_irqwire - one real interrupt line for several cards (2026-12-26).
 *
 * All ISA IRQs behind an ISA8888 end on one wire.  When it fires, the host
 * switches the line off and tells the emulator.  Then each card is asked once
 * (`look`), and only a card that has something gets its IRQ in the guest.  As
 * long as a card asks it is looked at again; when none does, the line comes on.
 * While the line is on, no card is read.
 *
 * Two things can go wrong with a shared wire, and both end in polling:
 *  - Something that nobody here looks at holds the wire (a floppy controller
 *    does that for a moment after each command).  The line then stays off a
 *    little, 1 ms, and up to 64 ms if it happens again at once.  The cards are
 *    looked at every ms meanwhile.
 *  - A card asks and the wire does not fire (its jumper is off).  Every 50 ms
 *    all cards are looked at once.  Three times in a row: that card is `polled`
 *    from then on, as without interrupts.
 *
 * now_us is the guest's time, wall_ms the host's.  Header only, no allocation.
 */
#ifndef ISA8888_IRQWIRE_H
#define ISA8888_IRQWIRE_H

#include <stdint.h>
#include <string.h>

#define ISA8888_IRQWIRE_CARDS     3u
#define ISA8888_IRQWIRE_LOOK_US   200.0   /* a card that asks: look again */
#define ISA8888_IRQWIRE_SLOW_US   10000.0 /* it asks for longer than this (the guest does not serve it): every ms */
#define ISA8888_IRQWIRE_CHECK_US  50000.0 /* the line is on: does a card ask in vain? */
#define ISA8888_IRQWIRE_CHECK_MS  5.0     /* ... the line has this long to fire */
#define ISA8888_IRQWIRE_AGAIN_US  5000.0  /* on for less than this: the same one again */
#define ISA8888_IRQWIRE_HOLD_US   1000.0
#define ISA8888_IRQWIRE_HOLD_MAX  64000.0
#define ISA8888_IRQWIRE_MISSES    3u

/* what a look says */
enum { ISA8888_IRQLOOK_QUIET = 0, ISA8888_IRQLOOK_ASKS = 1, ISA8888_IRQLOOK_LATER = 2 /* the card cannot be read now */,
       ISA8888_IRQLOOK_MASKED = 3 /* it asks, but its interrupt is switched off on the card: the wire may stay quiet */ };
typedef int (*isa8888_irqwire_look)(void *ctx, unsigned card);

typedef struct isa8888_irqwire {
  unsigned cards;
  int off;             /* the host's line is off: it fired, and has not come on again */
  int found;           /* since then a card asked */
  double next_us;      /* the next look */
  double check_us;     /* ... while the line is on: its own rhythm, whatever the other cards do */
  double until_us;     /* nobody asked: the line comes on again then */
  double on_us, off_us, hold_us;
  double doubt_ms;     /* a card asked while the line was on, seen at this time */
  unsigned doubt;      /* which ones, a bit each */
  unsigned asked;      /* since the line went off, a bit each */
  unsigned miss[ISA8888_IRQWIRE_CARDS];
  int polled[ISA8888_IRQWIRE_CARDS];     /* the wire does not work for this card */
  uint32_t fired, nobody, missed, count[ISA8888_IRQWIRE_CARDS];
} isa8888_irqwire;

static inline void isa8888_irqwire_init(isa8888_irqwire *w, unsigned cards, double now_us) {
  memset(w, 0, sizeof(*w));
  w->cards = cards < ISA8888_IRQWIRE_CARDS ? cards : ISA8888_IRQWIRE_CARDS;
  w->on_us = now_us - ISA8888_IRQWIRE_AGAIN_US;
  w->next_us = w->check_us = now_us + ISA8888_IRQWIRE_CHECK_US;
}

/* The host's line fired. */
static inline void isa8888_irqwire_fired(isa8888_irqwire *w, double now_us) {
  if (w->off)
    return;
  w->off = 1;
  w->found = 0;
  w->asked = w->doubt = 0; /* it fired after all */
  w->fired++;
  if (now_us - w->on_us >= ISA8888_IRQWIRE_AGAIN_US)
    w->hold_us = 0;
  w->next_us = w->off_us = now_us;
  w->until_us = -1;
}

/* Call it often (0.1 ms).  1 = let the host's line on again, now. */
static inline int isa8888_irqwire_step(isa8888_irqwire *w, double now_us, double wall_ms,
                                       isa8888_irqwire_look look, void *ctx) {
  unsigned i, asks = 0;
  int later = 0;
  if (!w->off && w->doubt && wall_ms - w->doubt_ms >= ISA8888_IRQWIRE_CHECK_MS) {
    for (i = 0; i < w->cards; ++i)
      if (w->doubt & (1u << i)) {
        w->missed++;
        if (++w->miss[i] >= ISA8888_IRQWIRE_MISSES)
          w->polled[i] = 1;
      }
    w->doubt = 0;
  }
  if (now_us < w->next_us)
    return 0;
  for (i = 0; i < w->cards; ++i) {
    int r;
    if (!w->off && (w->polled[i] || w->doubt))
      continue;
    r = look(ctx, i);
    if (r == ISA8888_IRQLOOK_ASKS || (w->off && r == ISA8888_IRQLOOK_MASKED))
      asks |= 1u << i;
    else if (r == ISA8888_IRQLOOK_LATER)
      later = 1;
  }
  if (!w->off) {
    if (asks) {
      w->doubt = asks;
      w->doubt_ms = wall_ms;
    }
    w->next_us = w->check_us = now_us + ISA8888_IRQWIRE_CHECK_US;
    return 0;
  }
  for (i = 0; i < w->cards; ++i)
    if (asks & ~w->asked & (1u << i)) {
      w->count[i]++;
      if (!w->asked && asks == (1u << i))
        w->miss[i] = 0; /* it alone: the wire works for it */
    }
  w->asked |= asks;
  if (asks || (later && w->until_us < 0)) {
    if (asks)
      w->found = 1;
    w->next_us = now_us + (now_us - w->off_us < ISA8888_IRQWIRE_SLOW_US ? ISA8888_IRQWIRE_LOOK_US : ISA8888_IRQWIRE_HOLD_US);
    return 0;
  }
  if (!w->found) {
    if (w->until_us < 0) {
      w->nobody++;
      w->hold_us = w->hold_us <= 0 ? ISA8888_IRQWIRE_HOLD_US : w->hold_us * 2;
      if (w->hold_us > ISA8888_IRQWIRE_HOLD_MAX)
        w->hold_us = ISA8888_IRQWIRE_HOLD_MAX;
      w->until_us = now_us + w->hold_us;
    }
    if (now_us < w->until_us) {
      w->next_us = now_us + ISA8888_IRQWIRE_HOLD_US;
      return 0;
    }
  }
  w->off = 0;
  w->on_us = now_us;
  w->next_us = w->check_us;
  return 1;
}

#endif
