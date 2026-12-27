/* SPDX-License-Identifier: MIT */
/* A made-up multi-I/O card for tests: two serial ports, a parallel port, a game port.  Plain data;
   the caller gives the time in microseconds and the 10-bit ISA port. */
#ifndef MULTI_CARD_H
#define MULTI_CARD_H
#include <stdint.h>
#include <string.h>

typedef struct mc_uart { uint16_t base; int kind; uint8_t r[8], dl[2], shift; int busy, have; uint64_t done; } mc_uart;
typedef struct multi_card {
  mc_uart u[2];             /* base 0 = not there; kind as enum isa8888_uart_kind */
  uint16_t lpt;
  int bidir, stick;         /* stick: axes connected, one bit each */
  int game;                 /* there is a game port */
  int fast;                 /* the serial clock is this many times too fast (0 = right) */
  uint8_t cut;              /* data bits that read 0 */
  int no_loop;              /* serial bytes get lost */
  uint8_t data, ctl;
  uint64_t trig;
  uint32_t strobes, irqs, leaks, resets;   /* what must not happen */
} multi_card;

static int mc_rd(multi_card *c, uint16_t p, uint8_t *v, uint64_t now)
{
  int i;
  for (i = 0; i < 2; ++i) {
    mc_uart *u = &c->u[i];
    int k = p - u->base;
    if (!u->base || k < 0 || k > 7) continue;
    if (u->busy && now >= u->done) { u->busy = 0; if (!c->no_loop) { u->have = 1; u->r[0] = u->shift; } }
    *v = u->r[k];
    if (k < 2 && (u->r[3] & 0x80)) *v = u->dl[k];
    else if (k == 0) u->have = 0;
    else if (k == 2) *v = (uint8_t)(1 | (u->r[2] & 1 ? (u->kind == 3 ? 0xC0 : u->kind == 2 ? 0x80 : 0) : 0));
    else if (k == 5) *v = (uint8_t)((u->busy ? 0 : 0x60) | u->have);
    else if (k == 6) { uint8_t m = u->r[4]; *v = m & 0x10 ? (uint8_t)((m & 1 ? 0x20 : 0) | (m & 2 ? 0x10 : 0) | (m & 4 ? 0x40 : 0) | (m & 8 ? 0x80 : 0)) : 0xB0; }
    else if (k == 7 && u->kind == 0) *v = 0xFF;
    *v = (uint8_t)(*v & ~c->cut);
    return 1;
  }
  if (c->lpt && p >= c->lpt && p < c->lpt + 3) {
    *v = p == c->lpt ? (c->bidir && (c->ctl & 0x20) ? 0xFF : c->data) : p == c->lpt + 1 ? 0x7F : (uint8_t)(0xC0 | c->ctl);
    *v = (uint8_t)(*v & ~c->cut);
    return 1;
  }
  if (c->game && p == 0x201) {
    *v = 0xF0;
    for (i = 0; i < 4; ++i) if (!(c->stick >> i & 1) || (c->trig && now < c->trig + 300u + 200u * (unsigned)i)) *v |= (uint8_t)(1 << i);
    return 1;
  }
  return 0;
}
static int mc_wr(multi_card *c, uint16_t p, uint8_t v, uint64_t now)
{
  int i;
  for (i = 0; i < 2; ++i) {
    mc_uart *u = &c->u[i];
    int k = p - u->base;
    if (!u->base || k < 0 || k > 7) continue;
    if (k < 2 && (u->r[3] & 0x80)) u->dl[k] = v;
    else if (k == 0) {
      if (!(u->r[4] & 0x10)) ++c->leaks;
      u->shift = v; u->busy = 1;
      u->done = now + (uint64_t)(u->dl[0] | u->dl[1] << 8) * 10u * 1000000u / 115200u / (c->fast ? (unsigned)c->fast : 1u);
    } else { if (k == 1 && v) ++c->irqs; u->r[k] = k == 1 ? v & 0x0F : k == 4 ? v & 0x1F : v; }
    return 1;
  }
  if (c->lpt && p >= c->lpt && p < c->lpt + 3) {
    if (p == c->lpt) c->data = v;
    if (p == c->lpt + 2) { if (v & 1) ++c->strobes; if (v & 0x10) ++c->irqs; if (!(v & 4)) ++c->resets; c->ctl = v & 0x3F; }
    return 1;
  }
  if (c->game && p == 0x201) { c->trig = now; return 1; }
  return 0;
}
#endif
