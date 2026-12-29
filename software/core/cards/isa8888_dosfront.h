/* SPDX-License-Identifier: MIT */
/*
 * isa8888_dosfront - the PC around a card, for games on real DOS.
 *
 * DOSBox-X has an emulated 8237 and PIC that the bridge (isa8888_bridge.c)
 * works with.  On real DOS a resident program catches the game's port
 * accesses instead (a V86 monitor and a DPMI host do the catching) and hands
 * them to this file, which supplies the same two chips:
 *
 *   - the card's ports go to the bridge,
 *   - the 8237 ports go to a shadow (hw/vdma8237.c).  With env.port_in and
 *     env.port_out the PC's own 8237 gets them too, with the card's channel
 *     always masked there, so the other channels keep working.  The second
 *     8237 (C0h-DFh) too, only with a 16-bit channel (cfg.dma16),
 *   - the card's interrupt is a call of the game's handler, made from the
 *     tick when env.irq_open says the PC would take it.  So is the MIDI port's
 *     (cfg.midi_irq), an interrupt of its own.
 *
 * No OS headers, no globals.  One thread.  A tick may interrupt a port access
 * only if the caller lets it: it then does nothing but count (`busy_ticks`).
 */
#ifndef ISA8888_DOSFRONT_H
#define ISA8888_DOSFRONT_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_dosfront isa8888_dosfront;

typedef struct isa8888_dosfront_env {
  void *ctx;
  /* 1 = the PC would take this interrupt now: not masked in its PIC, and
     interrupts are on in the interrupted program. */
  int (*irq_open)(void *ctx, unsigned irq);
  /* Run the game's handler for this interrupt; returns when it has ended. */
  void (*irq_call)(void *ctx, unsigned irq);
  /* The game's memory, by the physical address it gave the 8237. */
  void (*mem_read)(void *ctx, uint32_t phys, uint8_t *dst, uint32_t n);
  void (*log)(void *ctx, int level, const char *msg); /* optional */
  /* Optional, both or neither: the PC's own port, not caught. */
  uint8_t (*port_in)(void *ctx, uint16_t port);
  void (*port_out)(void *ctx, uint16_t port, uint8_t val);
  /* Optional: uploads in the background, as in isa8888_host. */
  int (*job_start)(void *ctx, void (*fn)(void *arg), void *arg);
  int (*job_done)(void *ctx, int wait);
  /* Optional: the time in us, for the joystick port, as in isa8888_host. */
  uint64_t (*guest_us)(void *ctx);
} isa8888_dosfront_env;

typedef struct isa8888_dosfront_stats {
  uint32_t ins, outs;     /* accesses caught */
  uint32_t dma_accesses;  /* of them, to the 8237 */
  uint32_t ticks, busy_ticks;
  uint32_t irqs;          /* handler calls */
  uint32_t irq_waits;     /* ticks on which an interrupt could not be given */
  uint32_t reentered;     /* accesses that came during another one: refused (must be 0) */
  uint32_t irq_stays;     /* handler calls that left the card asking, after five rounds of that */
  uint32_t midi_irqs;     /* handler calls for the MIDI port (cfg.midi_irq) */
  uint32_t irqs2;         /* of irqs: those of the second card */
} isa8888_dosfront_stats;

/* cfg as for isa8888_create; its ranges are the ports to catch.  NULL when
   the bridge refuses or the memory is not there. */
isa8888_dosfront *isa8888_dosfront_create(const isa8888_config *cfg, const isa8888_backend *be,
                                          const isa8888_dosfront_env *env);
/* A second card for the same game, as a Sound Blaster and a GUS, right after
   the create: another backend of the same ISA8888 (isa8888_pair makes the
   two), with ports, an IRQ and a DMA channel of its own.  Not for a Sound
   Blaster: the uploads in the background (env.job_start), one job at a time.
   The real interrupt (_wire, _look) is the first card's.  0 = ok. */
int isa8888_dosfront_add(isa8888_dosfront *f, const isa8888_config *cfg, const isa8888_backend *be);
/* The cards silenced and let go of. */
void isa8888_dosfront_destroy(isa8888_dosfront *f);

/* 1 = this port must be caught (card or 8237). */
int isa8888_dosfront_owns(const isa8888_dosfront *f, uint16_t port);

/* A caught access, width 1, 2 or 4. */
uint32_t isa8888_dosfront_in(isa8888_dosfront *f, uint16_t port, unsigned width);
void isa8888_dosfront_out(isa8888_dosfront *f, uint16_t port, unsigned width, uint32_t val);

/* About every millisecond, from a timer interrupt already acknowledged at
   the PIC.  Runs the bridge's tick and gives the game its interrupt. */
void isa8888_dosfront_tick(isa8888_dosfront *f);

/* The card's real interrupt (after isa8888_set_irq_line(bridge, 2)): it came,
   and the caller has switched the line off.  Gives the game its interrupt for
   as long as the card asks.  0 = the card is quiet: the line can come on
   again.  1 = not yet, call again at the next tick: an upload has the card, or
   the game cannot take the interrupt.  *asked = the card did ask. */
int isa8888_dosfront_wire(isa8888_dosfront *f, int *asked);
/* One look at the card with the line on (isa8888_irq_look, 2 = not now). */
int isa8888_dosfront_look(isa8888_dosfront *f);

isa8888_bridge *isa8888_dosfront_bridge(isa8888_dosfront *f);
isa8888_bridge *isa8888_dosfront_bridge2(isa8888_dosfront *f); /* the second card's, or NULL */
void isa8888_dosfront_get_stats(const isa8888_dosfront *f, isa8888_dosfront_stats *st);

#ifdef __cplusplus
}
#endif
#endif
