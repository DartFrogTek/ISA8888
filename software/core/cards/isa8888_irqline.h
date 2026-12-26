/* SPDX-License-Identifier: MIT */
/*
 * isa8888_irqline - a real interrupt line for a guest's own card driver
 * (2026-12-26).  Knows no card.
 *
 * The host switches the line off when a card pulls it, and tells the emulator.
 * The emulator raises the guest's IRQ, the guest's driver serves the card, and
 * then the line may come on again.  If the card still asks, it interrupts again.
 *
 * When has the guest finished?  Its end-of-interrupt command says so, but many
 * handlers send that first and serve the card after it.  On a real PC the
 * interrupt controller looks at the edge, so a line that stays up does not
 * interrupt twice; here the line coming on too early would.  So after the
 * end-of-interrupt this also waits until the guest has used the card and then
 * left it alone for ISA8888_IRQLINE_QUIET_US, at most ISA8888_IRQLINE_MAX_US in
 * all.  A guest that never uses the card gets one interrupt per
 * ISA8888_IRQLINE_MAX_US at most, whatever the line does.
 *
 * Times are the guest's, in microseconds.  Header only, no allocation.
 */
#ifndef ISA8888_IRQLINE_H
#define ISA8888_IRQLINE_H

#include <stdint.h>

#define ISA8888_IRQLINE_QUIET_US 50.0
#define ISA8888_IRQLINE_MAX_US   1000.0

enum isa8888_irqline_state {
  ISA8888_IRQLINE_ON = 0, /* waiting for the card */
  ISA8888_IRQLINE_RAISED, /* the guest has its IRQ, the host's line is off */
  ISA8888_IRQLINE_SERVED  /* the guest sent its end-of-interrupt */
};

typedef struct isa8888_irqline {
  int state;
  int used;          /* the guest used the card since the IRQ */
  double used_us;    /* when, the last time */
  double served_us;
  uint32_t raised, resumed, untouched; /* untouched: the guest never used the card */
} isa8888_irqline;

/* The host's line fired.  1 = raise the guest's IRQ now. */
static inline int isa8888_irqline_fired(isa8888_irqline *l) {
  if (l->state != ISA8888_IRQLINE_ON)
    return 0;
  l->state = ISA8888_IRQLINE_RAISED;
  l->used = 0;
  l->raised++;
  return 1;
}

/* The guest read or wrote a port of the card. */
static inline void isa8888_irqline_used(isa8888_irqline *l, double now_us) {
  if (l->state == ISA8888_IRQLINE_ON)
    return;
  l->used = 1;
  l->used_us = now_us;
}

/* The guest's end-of-interrupt for this IRQ. */
static inline void isa8888_irqline_served(isa8888_irqline *l, double now_us) {
  if (l->state != ISA8888_IRQLINE_RAISED)
    return;
  l->state = ISA8888_IRQLINE_SERVED;
  l->served_us = now_us;
}

/* 1 = lower the guest's IRQ and let the host's line on again, now. */
static inline int isa8888_irqline_done(isa8888_irqline *l, double now_us) {
  double from;
  if (l->state != ISA8888_IRQLINE_SERVED)
    return 0;
  if (now_us - l->served_us < ISA8888_IRQLINE_MAX_US) {
    if (!l->used)
      return 0;
    from = l->used_us > l->served_us ? l->used_us : l->served_us;
    if (now_us - from < ISA8888_IRQLINE_QUIET_US)
      return 0;
  }
  if (!l->used)
    l->untouched++;
  l->resumed++;
  l->state = ISA8888_IRQLINE_ON;
  return 1;
}

#endif
