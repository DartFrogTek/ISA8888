/* SPDX-License-Identifier: MIT */
/* The PC's DMA and interrupt chips for a card on real DOS: see the header. */
#include "isa8888_dosfront.h"
#include "../include/isa8888/vdma8237.h"
#include <stdlib.h>
#include <string.h>

typedef struct df_card {
  isa8888_dosfront *f;
  isa8888_config cfg;
  isa8888_bridge *br;
  int pending;  /* the card asks for its interrupt */
  unsigned again;  /* rounds that left the card asking: 0 = quiet */
  uint32_t next;   /* then not before this tick */
} df_card;

struct isa8888_dosfront {
  isa8888_dosfront_env env;
  df_card card[2];
  int n;        /* cards */
  isa8888_vdma dma;
  int busy;     /* inside a bridge */
  int midi;     /* the MIDI port asks for its interrupt */
  int in_irq;   /* a handler of the game is running: no other inside it */
  isa8888_dosfront_stats st;
};

/* ---- what the bridge asks of the PC ---- */

static void irq_is(df_card *k, unsigned irq, int on)
{
  if (k->cfg.midi_irq >= 0 && irq == (unsigned)k->cfg.midi_irq)
    k->f->midi = on;
  else
    k->pending = on;
}
static void h_raise(void *c, unsigned irq) { irq_is((df_card *)c, irq, 1); }
static void h_lower(void *c, unsigned irq) { irq_is((df_card *)c, irq, 0); }

static int h_dma_get(void *c, unsigned ch, isa8888_dma_state *st)
{
  const isa8888_dosfront *f = ((const df_card *)c)->f;
  const isa8888_vdma_channel *k;
  if (ch > 7u || ch == 4u)
    return -1;
  k = &f->dma.ch[ch];
  memset(st, 0, sizeof(*st));
  st->is16 = ch > 4u;
  st->page_base = (uint32_t)(st->is16 ? k->page & 0xFEu : k->page) << 16;
  st->base_addr = k->base_addr;
  st->cur_addr = k->cur_addr;
  st->base_count = k->base_count;
  st->cur_count = k->cur_count;
  st->masked = k->masked;
  st->autoinit = (k->mode & ISA8888_DMA_MODE_AUTO_INIT) ? 1u : 0u;
  st->decrement = (k->mode & ISA8888_DMA_MODE_ADDRESS_DEC) ? 1u : 0u;
  st->dir = isa8888_vdma_direction(&f->dma, ch);
  st->tc = (uint8_t)(((ch > 3u ? f->dma.status1 : f->dma.status0) >> (ch & 3u)) & 1u);
  return 0;
}

static void h_dma_set(void *c, unsigned ch, const isa8888_dma_state *st)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  uint8_t bit = (uint8_t)(1u << (ch & 3u));
  uint8_t *mask = ch > 3u ? &f->dma.mask1 : &f->dma.mask0;
  if (ch > 7u || ch == 4u)
    return;
  f->dma.ch[ch].cur_addr = st->cur_addr;
  f->dma.ch[ch].cur_count = st->cur_count;
  f->dma.ch[ch].masked = st->masked ? 1u : 0u;
  if (st->masked)
    *mask |= bit;
  else
    *mask &= (uint8_t)~bit;
  if (st->tc)
    *(ch > 3u ? &f->dma.status1 : &f->dma.status0) |= bit;
}

static void h_mem_read(void *c, uint32_t phys, uint8_t *dst, uint32_t n)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  f->env.mem_read(f->env.ctx, phys, dst, n);
}

static void h_log(void *c, int level, const char *msg)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  if (f->env.log)
    f->env.log(f->env.ctx, level, msg);
}

static uint64_t h_guest_us(void *c)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  return f->env.guest_us(f->env.ctx);
}

static int h_job_start(void *c, void (*fn)(void *), void *arg)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  return f->env.job_start(f->env.ctx, fn, arg);
}

static int h_job_done(void *c, int wait)
{
  isa8888_dosfront *f = ((df_card *)c)->f;
  return f->env.job_done(f->env.ctx, wait);
}

/* ---- the 8237 ---- */

/* The first controller and its page registers. */
static int is_dma(uint16_t port)
{
  return port <= 0x0Fu || port == 0x81u || port == 0x82u || port == 0x83u || port == 0x87u;
}

/* The second one, for 16-bit channels: caught only for a card that has one
   (cfg.dma16), else it is left to the PC. */
static int is_dma2(uint16_t port)
{
  return (port >= 0xC0u && port <= 0xDFu) || (port >= 0x89u && port <= 0x8Bu);
}

static int has_pc(const isa8888_dosfront *f) { return f->env.port_in && f->env.port_out; }

/* The channels of our cards, a bit each. */
static uint8_t channels(const isa8888_dosfront *f)
{
  uint8_t m = 0;
  int i;
  for (i = 0; i < f->n; ++i)
    if (f->card[i].cfg.dma >= 0)
      m |= (uint8_t)(1u << f->card[i].cfg.dma);
  return m;
}

/* The same for the second controller, bit 1 = channel 5. */
static uint8_t channels2(const isa8888_dosfront *f)
{
  uint8_t m = 0;
  int i;
  for (i = 0; i < f->n; ++i)
    if (f->card[i].cfg.dma16 > 4)
      m |= (uint8_t)(1u << (f->card[i].cfg.dma16 - 4));
  return m;
}

static uint8_t dma2_in(isa8888_dosfront *f, uint16_t port)
{
  uint8_t pc = 0xFF, v, ours = channels2(f);
  if (has_pc(f))
    pc = f->env.port_in(f->env.ctx, port);
  if (port >= 0xC0u && port <= 0xCFu && !(port & 1u)) {
    unsigned c = (port - 0xC0u) >> 2;
    const isa8888_vdma_channel *k = &f->dma.ch[4u + c];
    uint16_t w = (port & 2u) ? k->cur_count : k->cur_addr;
    v = f->dma.flipflop1 ? (uint8_t)(w >> 8) : (uint8_t)w;
    f->dma.flipflop1 ^= 1u;
    return !has_pc(f) || (ours >> c & 1u) ? v : pc;
  }
  if (port == 0xD0u) {
    uint8_t mine = (uint8_t)(ours | ours << 4);
    v = isa8888_vdma_in(&f->dma, port);
    return has_pc(f) ? (uint8_t)((pc & ~mine) | (v & mine)) : v;
  }
  if (port < 0xC0u || port == 0xDEu)
    return isa8888_vdma_in(&f->dma, port);
  return pc;
}

static void dma2_out(isa8888_dosfront *f, uint16_t port, uint8_t val)
{
  uint8_t ours = channels2(f);
  int one = ours >> (val & 3u) & 1, i;
  int all = port == 0xDAu || port == 0xDCu || port == 0xDEu;
  if (has_pc(f)) {
    /* as below: never a card's channel on the PC's own chip */
    if (port == 0xDCu)
      f->env.port_out(f->env.ctx, 0xDE, ours);
    else if (port == 0xDEu)
      f->env.port_out(f->env.ctx, 0xDE, (uint8_t)(val | ours));
    else if (port == 0xD4u && one)
      f->env.port_out(f->env.ctx, 0xD4, (uint8_t)(val | 4u));
    else if (port != 0xD2u || !one)
      f->env.port_out(f->env.ctx, port, val);
  }
  if (port == 0xDAu) { /* a master clear, of this controller only */
    for (i = 4; i < 8; ++i)
      f->dma.ch[i].masked = 1;
    f->dma.mask1 = 0x0F;
    f->dma.flipflop1 = 0;
    f->dma.status1 = 0;
  } else {
    isa8888_vdma_out(&f->dma, port, val);
  }
  for (i = 0; i < f->n; ++i) {
    int ch = f->card[i].cfg.dma16;
    if (ch > 4 && (all || (port == 0xD4u && (int)(val & 3u) == ch - 4)))
      isa8888_dma_mask_event(f->card[i].br, (unsigned)ch, f->dma.ch[ch].masked);
  }
}

static uint8_t dma_in(isa8888_dosfront *f, uint16_t port)
{
  unsigned ch = port >> 1;
  uint8_t pc = 0xFF, v, ours = channels(f);
  /* The PC's chip is read too: its flip-flop goes along with ours. */
  if (has_pc(f))
    pc = f->env.port_in(f->env.ctx, port);
  if (port <= 7u) {
    const isa8888_vdma_channel *k = &f->dma.ch[ch];
    uint16_t w = (port & 1u) ? k->cur_count : k->cur_addr;
    v = f->dma.flipflop0 ? (uint8_t)(w >> 8) : (uint8_t)w;
    f->dma.flipflop0 ^= 1u;
    return !has_pc(f) || (ours >> ch & 1u) ? v : pc;
  }
  if (port == 0x08u) {
    uint8_t mine = (uint8_t)(ours | ours << 4);
    v = isa8888_vdma_in(&f->dma, port);
    return has_pc(f) ? (uint8_t)((pc & ~mine) | (v & mine)) : v;
  }
  if (port >= 0x80u || port == 0x0Fu)
    return isa8888_vdma_in(&f->dma, port);
  return pc;
}

static void dma_out(isa8888_dosfront *f, uint16_t port, uint8_t val)
{
  uint8_t ours = channels(f);
  int one = ours >> (val & 3u) & 1, i; /* ports 09h to 0Bh: about a channel of ours */
  int all = port == 0x0Du || port == 0x0Eu || port == 0x0Fu;
  if (has_pc(f)) {
    /* never a card's channel: nothing drives it on the PC's own chip */
    if (port == 0x0Eu)
      f->env.port_out(f->env.ctx, 0x0F, ours);
    else if (port == 0x0Fu)
      f->env.port_out(f->env.ctx, 0x0F, (uint8_t)(val | ours));
    else if (port == 0x0Au && one)
      f->env.port_out(f->env.ctx, 0x0A, (uint8_t)(val | 4u));
    else if (port != 0x09u || !one) /* no software request on it either */
      f->env.port_out(f->env.ctx, port, val);
  }
  if (port == 0x0Du) {
    /* A master clear: the masks, the flip-flop and the status; the page
       registers are not in the chip, the addresses stay. */
    for (i = 0; i < 4; ++i)
      f->dma.ch[i].masked = 1;
    f->dma.mask0 = 0x0F;
    f->dma.flipflop0 = 0;
    f->dma.status0 = 0;
  } else {
    isa8888_vdma_out(&f->dma, port, val);
  }
  for (i = 0; i < f->n; ++i) {
    int ch = f->card[i].cfg.dma;
    if (ch >= 0 && (all || (port == 0x0Au && (int)(val & 3u) == ch)))
      isa8888_dma_mask_event(f->card[i].br, (unsigned)ch, f->dma.ch[ch].masked);
  }
}

/* ---- public ---- */

static int add(isa8888_dosfront *f, const isa8888_config *cfg, const isa8888_backend *be)
{
  const isa8888_dosfront_env *env = &f->env;
  df_card *k = &f->card[f->n];
  isa8888_host h;
  if (cfg->dma > 3 || cfg->dma16 > 7 || cfg->dma16 == 4 || (cfg->midi_irq >= 0 && cfg->midi_irq == cfg->irq))
    return 0;
  k->f = f;
  k->cfg = *cfg;
  if (k->cfg.dma16 >= 0 && k->cfg.dma16 < 5)
    k->cfg.dma16 = -1;
  memset(&h, 0, sizeof(h));
  h.ctx = k;
  h.raise_irq = h_raise;
  h.lower_irq = h_lower;
  h.dma_get = h_dma_get;
  h.dma_set = h_dma_set;
  h.mem_read = h_mem_read;
  h.log = h_log;
  if (env->job_start && env->job_done && cfg->card != ISA8888_CARD_SB) {
    h.job_start = h_job_start;
    h.job_done = h_job_done;
  }
  if (env->guest_us)
    h.guest_us = h_guest_us;
  k->br = isa8888_create(cfg, be, &h);
  if (!k->br)
    return 0;
  ++f->n;
  return 1;
}

isa8888_dosfront *isa8888_dosfront_create(const isa8888_config *cfg, const isa8888_backend *be,
                                          const isa8888_dosfront_env *env)
{
  isa8888_dosfront *f;
  if (!cfg || !be || !env || !env->irq_open || !env->irq_call || !env->mem_read)
    return NULL;
  f = (isa8888_dosfront *)calloc(1, sizeof(*f));
  if (!f)
    return NULL;
  f->env = *env;
  isa8888_vdma_reset(&f->dma);
  if (!add(f, cfg, be)) {
    free(f);
    return NULL;
  }
  return f;
}

int isa8888_dosfront_add(isa8888_dosfront *f, const isa8888_config *cfg, const isa8888_backend *be)
{
  const isa8888_config *a = &f->card[0].cfg;
  if (f->n != 1 || !cfg || !be || (cfg->irq >= 0 && (cfg->irq == a->irq || cfg->irq == a->midi_irq)) ||
      (cfg->dma >= 0 && cfg->dma == a->dma) || (cfg->midi_irq >= 0 && (a->midi_irq >= 0 || cfg->midi_irq == a->irq)))
    return -1;
  return add(f, cfg, be) ? 0 : -1;
}

void isa8888_dosfront_destroy(isa8888_dosfront *f)
{
  if (!f)
    return;
  while (f->n) {
    isa8888_quiesce(f->card[--f->n].br);
    isa8888_destroy(f->card[f->n].br);
  }
  free(f);
}

/* The card that has this port. */
static isa8888_bridge *owner(const isa8888_dosfront *f, uint16_t port)
{
  int i;
  for (i = 0; i < f->n; ++i)
    if (isa8888_owns_port(f->card[i].br, port))
      return f->card[i].br;
  return NULL;
}

int isa8888_dosfront_owns(const isa8888_dosfront *f, uint16_t port)
{
  return owner(f, port) != NULL || (channels(f) && is_dma(port)) || (channels2(f) && is_dma2(port));
}

static uint8_t in8(isa8888_dosfront *f, uint16_t port)
{
  isa8888_bridge *br;
  if (channels(f) && is_dma(port)) {
    ++f->st.dma_accesses;
    return dma_in(f, port);
  }
  if (channels2(f) && is_dma2(port)) {
    ++f->st.dma_accesses;
    return dma2_in(f, port);
  }
  br = owner(f, port);
  return br ? isa8888_io_read(br, port) : 0xFFu;
}

static void out8(isa8888_dosfront *f, uint16_t port, uint8_t val)
{
  isa8888_bridge *br;
  if (channels(f) && is_dma(port)) {
    ++f->st.dma_accesses;
    dma_out(f, port, val);
  } else if (channels2(f) && is_dma2(port)) {
    ++f->st.dma_accesses;
    dma2_out(f, port, val);
  } else if ((br = owner(f, port)) != NULL) {
    isa8888_io_write(br, port, val);
  }
}

static uint16_t in16(isa8888_dosfront *f, uint16_t port)
{
  isa8888_bridge *br = owner(f, port);
  uint8_t lo;
  if (br && br == owner(f, (uint16_t)(port + 1u)))
    return isa8888_io_read16(br, port);
  lo = in8(f, port);
  return (uint16_t)(lo | ((uint16_t)in8(f, (uint16_t)(port + 1u)) << 8));
}

static void out16(isa8888_dosfront *f, uint16_t port, uint16_t val)
{
  isa8888_bridge *br = owner(f, port);
  if (br && br == owner(f, (uint16_t)(port + 1u))) {
    isa8888_io_write16(br, port, val);
    return;
  }
  out8(f, port, (uint8_t)val);
  out8(f, (uint16_t)(port + 1u), (uint8_t)(val >> 8));
}

uint32_t isa8888_dosfront_in(isa8888_dosfront *f, uint16_t port, unsigned width)
{
  uint32_t v;
  if (f->busy) {
    ++f->st.reentered;
    return 0xFFFFFFFFu;
  }
  f->busy = 1;
  ++f->st.ins;
  if (width == 1u) {
    v = in8(f, port);
  } else {
    v = in16(f, port);
    if (width == 4u)
      v |= (uint32_t)in16(f, (uint16_t)(port + 2u)) << 16;
  }
  f->busy = 0;
  return v;
}

void isa8888_dosfront_out(isa8888_dosfront *f, uint16_t port, unsigned width, uint32_t val)
{
  if (f->busy) {
    ++f->st.reentered;
    return;
  }
  f->busy = 1;
  ++f->st.outs;
  if (width == 1u) {
    out8(f, port, (uint8_t)val);
  } else {
    out16(f, port, (uint16_t)val);
    if (width == 4u)
      out16(f, (uint16_t)(port + 2u), (uint16_t)(val >> 16));
  }
  f->busy = 0;
}

/* What is pending goes to the game's handler. */
static void give(df_card *k)
{
  isa8888_dosfront *f = k->f;
  unsigned n, most;
  if (k->cfg.irq < 0 || f->in_irq)
    return;
  /* After a handler the card is asked again: with several voices the next
     event is often there already.  A few times at most, so a handler that
     does not acknowledge its card cannot hold the PC.  If the card still asks
     then, it is let alone for a while, longer each time: on a real ISA bus the
     line that stays up would be no interrupt at all.  Doom's sound library
     leaves an event like that for seconds, and its game stood nearly still
     with a call at each tick (simulation, 2026-12-26). */
  if (k->pending && k->again && (int32_t)(k->next - f->st.ticks) > 0)
    return;
  most = k->again > 1u ? 1u : 4u;
  for (n = 0; k->pending && n < most; ++n) {
    if (!f->env.irq_open(f->env.ctx, (unsigned)k->cfg.irq)) {
      ++f->st.irq_waits;
      return;
    }
    k->pending = 0;
    f->in_irq = 1;
    ++f->st.irqs;
    if (k != f->card)
      ++f->st.irqs2;
    f->env.irq_call(f->env.ctx, (unsigned)k->cfg.irq);
    f->in_irq = 0;
    if (f->busy)
      return;
    f->busy = 1;
    isa8888_poll_irq(k->br);
    f->busy = 0;
  }
  if (!k->pending) {
    k->again = 0;
  } else if (n) {
    if (k->again < 5u)
      ++k->again;
    else
      ++f->st.irq_stays;
    k->next = f->st.ticks + (1u << (k->again - 1u));
  }
}

/* The MIDI port's: each byte that waits for the game is an interrupt of its
   own.  The handler's reads say whether there is another one; for the next note
   of a chord the port takes some 60 us, so that is waited for. */
static void give_midi(isa8888_dosfront *f)
{
  df_card *k = &f->card[f->n > 1 && f->card[1].cfg.midi_irq >= 0];
  unsigned n;
  for (n = 0; f->midi && !f->in_irq && !f->busy && n < 8u; ++n) {
    if (!f->env.irq_open(f->env.ctx, (unsigned)k->cfg.midi_irq))
      return;
    f->midi = 0;
    f->in_irq = 1;
    ++f->st.midi_irqs;
    f->env.irq_call(f->env.ctx, (unsigned)k->cfg.midi_irq);
    f->in_irq = 0;
    if (f->env.guest_us && !f->busy) {
      uint64_t t = f->env.guest_us(f->env.ctx);
      f->busy = 1;
      while (!f->midi && isa8888_midi_poll(k->br) && f->env.guest_us(f->env.ctx) - t < 100u) {
      }
      f->busy = 0;
    }
  }
}

void isa8888_dosfront_tick(isa8888_dosfront *f)
{
  int i;
  ++f->st.ticks;
  if (f->busy) {
    ++f->st.busy_ticks;
    return;
  }
  f->busy = 1;
  for (i = 0; i < f->n; ++i)
    isa8888_tick(f->card[i].br);
  f->busy = 0;
  for (i = 0; i < f->n && !f->busy; ++i)
    give(&f->card[i]);
  give_midi(f);
}

int isa8888_dosfront_look(isa8888_dosfront *f)
{
  int r;
  if (f->busy || f->in_irq)
    return 2;
  f->busy = 1;
  r = isa8888_irq_look(f->card[0].br);
  f->busy = 0;
  return r;
}

int isa8888_dosfront_wire(isa8888_dosfront *f, int *asked)
{
  unsigned n;
  for (n = 0; n < 4u; ++n) {
    int r = isa8888_dosfront_look(f);
    if (r == 1)
      *asked = 1;
    else if (r == 2)
      return 1;
    give(&f->card[0]);
    if (f->card[0].pending)
      return 1;
    if (r != 1)
      return 0;
  }
  return 1;
}

isa8888_bridge *isa8888_dosfront_bridge(isa8888_dosfront *f) { return f->card[0].br; }
isa8888_bridge *isa8888_dosfront_bridge2(isa8888_dosfront *f) { return f->n > 1 ? f->card[1].br : NULL; }

void isa8888_dosfront_get_stats(const isa8888_dosfront *f, isa8888_dosfront_stats *st) { *st = f->st; }
