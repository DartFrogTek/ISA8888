/* SPDX-License-Identifier: MIT */
/* The PC's DMA and interrupt chips for a card on real DOS: see the header. */
#include "isa8888_dosfront.h"
#include "../include/isa8888/vdma8237.h"
#include <stdlib.h>
#include <string.h>

struct isa8888_dosfront {
  isa8888_config cfg;
  isa8888_dosfront_env env;
  isa8888_bridge *br;
  isa8888_vdma dma;
  int busy;     /* inside the bridge */
  int pending;  /* the card asks for its interrupt */
  int in_irq;   /* the game's handler is running */
  unsigned again;  /* rounds that left the card asking: 0 = quiet */
  uint32_t next;   /* then not before this tick */
  isa8888_dosfront_stats st;
};

/* ---- what the bridge asks of the PC ---- */

static void h_raise(void *c, unsigned irq) { (void)irq; ((isa8888_dosfront *)c)->pending = 1; }
static void h_lower(void *c, unsigned irq) { (void)irq; ((isa8888_dosfront *)c)->pending = 0; }

static int h_dma_get(void *c, unsigned ch, isa8888_dma_state *st)
{
  const isa8888_dosfront *f = (const isa8888_dosfront *)c;
  const isa8888_vdma_channel *k;
  if (ch > 3u)
    return -1;
  k = &f->dma.ch[ch];
  memset(st, 0, sizeof(*st));
  st->page_base = (uint32_t)k->page << 16;
  st->base_addr = k->base_addr;
  st->cur_addr = k->cur_addr;
  st->base_count = k->base_count;
  st->cur_count = k->cur_count;
  st->masked = k->masked;
  st->autoinit = (k->mode & ISA8888_DMA_MODE_AUTO_INIT) ? 1u : 0u;
  st->decrement = (k->mode & ISA8888_DMA_MODE_ADDRESS_DEC) ? 1u : 0u;
  st->dir = isa8888_vdma_direction(&f->dma, ch);
  st->tc = (uint8_t)((f->dma.status0 >> ch) & 1u);
  return 0;
}

static void h_dma_set(void *c, unsigned ch, const isa8888_dma_state *st)
{
  isa8888_dosfront *f = (isa8888_dosfront *)c;
  if (ch > 3u)
    return;
  f->dma.ch[ch].cur_addr = st->cur_addr;
  f->dma.ch[ch].cur_count = st->cur_count;
  f->dma.ch[ch].masked = st->masked ? 1u : 0u;
  if (st->masked)
    f->dma.mask0 |= (uint8_t)(1u << ch);
  else
    f->dma.mask0 &= (uint8_t)~(1u << ch);
  if (st->tc)
    f->dma.status0 |= (uint8_t)(1u << ch);
}

static void h_mem_read(void *c, uint32_t phys, uint8_t *dst, uint32_t n)
{
  isa8888_dosfront *f = (isa8888_dosfront *)c;
  f->env.mem_read(f->env.ctx, phys, dst, n);
}

static void h_log(void *c, int level, const char *msg)
{
  isa8888_dosfront *f = (isa8888_dosfront *)c;
  if (f->env.log)
    f->env.log(f->env.ctx, level, msg);
}

static int h_job_start(void *c, void (*fn)(void *), void *arg)
{
  isa8888_dosfront *f = (isa8888_dosfront *)c;
  return f->env.job_start(f->env.ctx, fn, arg);
}

static int h_job_done(void *c, int wait)
{
  isa8888_dosfront *f = (isa8888_dosfront *)c;
  return f->env.job_done(f->env.ctx, wait);
}

/* ---- the 8237 ---- */

/* The first controller and its page registers.  The second one (C0h-DFh) is
   left to the PC: no card here uses a 16-bit channel. */
static int is_dma(uint16_t port)
{
  return port <= 0x0Fu || port == 0x81u || port == 0x82u || port == 0x83u || port == 0x87u;
}

static int has_pc(const isa8888_dosfront *f) { return f->env.port_in && f->env.port_out; }

static uint8_t dma_in(isa8888_dosfront *f, uint16_t port)
{
  unsigned ch = port >> 1;
  uint8_t pc = 0xFF, v;
  /* The PC's chip is read too: its flip-flop goes along with ours. */
  if (has_pc(f))
    pc = f->env.port_in(f->env.ctx, port);
  if (port <= 7u) {
    const isa8888_vdma_channel *k = &f->dma.ch[ch];
    uint16_t w = (port & 1u) ? k->cur_count : k->cur_addr;
    v = f->dma.flipflop0 ? (uint8_t)(w >> 8) : (uint8_t)w;
    f->dma.flipflop0 ^= 1u;
    return !has_pc(f) || ch == (unsigned)f->cfg.dma ? v : pc;
  }
  if (port == 0x08u) {
    uint8_t mine = (uint8_t)(0x11u << f->cfg.dma);
    v = isa8888_vdma_in(&f->dma, port);
    return has_pc(f) ? (uint8_t)((pc & ~mine) | (v & mine)) : v;
  }
  if (port >= 0x80u || port == 0x0Fu)
    return isa8888_vdma_in(&f->dma, port);
  return pc;
}

static void dma_out(isa8888_dosfront *f, uint16_t port, uint8_t val)
{
  unsigned ch = (unsigned)f->cfg.dma;
  int mask_write = (port == 0x0Au && (val & 3u) == ch) || port == 0x0Du || port == 0x0Eu || port == 0x0Fu;
  if (has_pc(f)) {
    /* never the card's channel: nothing drives it on the PC's own chip */
    if (port == 0x0Eu)
      f->env.port_out(f->env.ctx, 0x0F, (uint8_t)(1u << ch));
    else if (port == 0x0Fu)
      f->env.port_out(f->env.ctx, 0x0F, (uint8_t)(val | (1u << ch)));
    else if (port == 0x0Au && (val & 3u) == ch)
      f->env.port_out(f->env.ctx, 0x0A, (uint8_t)(val | 4u));
    else if (port != 0x09u || (val & 3u) != ch) /* no software request on it either */
      f->env.port_out(f->env.ctx, port, val);
  }
  if (port == 0x0Du) {
    /* A master clear: the masks, the flip-flop and the status; the page
       registers are not in the chip, the addresses stay. */
    unsigned i;
    for (i = 0; i < 4u; ++i)
      f->dma.ch[i].masked = 1;
    f->dma.mask0 = 0x0F;
    f->dma.flipflop0 = 0;
    f->dma.status0 = 0;
  } else {
    isa8888_vdma_out(&f->dma, port, val);
  }
  if (mask_write)
    isa8888_dma_mask_event(f->br, ch, f->dma.ch[ch].masked);
}

/* ---- public ---- */

isa8888_dosfront *isa8888_dosfront_create(const isa8888_config *cfg, const isa8888_backend *be,
                                          const isa8888_dosfront_env *env)
{
  isa8888_dosfront *f;
  isa8888_host h;
  if (!cfg || !be || !env || !env->irq_open || !env->irq_call || !env->mem_read || cfg->dma > 3)
    return NULL;
  f = (isa8888_dosfront *)calloc(1, sizeof(*f));
  if (!f)
    return NULL;
  f->cfg = *cfg;
  f->env = *env;
  isa8888_vdma_reset(&f->dma);
  memset(&h, 0, sizeof(h));
  h.ctx = f;
  h.raise_irq = h_raise;
  h.lower_irq = h_lower;
  h.dma_get = h_dma_get;
  h.dma_set = h_dma_set;
  h.mem_read = h_mem_read;
  h.log = h_log;
  if (env->job_start && env->job_done) {
    h.job_start = h_job_start;
    h.job_done = h_job_done;
  }
  f->br = isa8888_create(cfg, be, &h);
  if (!f->br) {
    free(f);
    return NULL;
  }
  return f;
}

void isa8888_dosfront_destroy(isa8888_dosfront *f)
{
  if (!f)
    return;
  isa8888_quiesce(f->br);
  isa8888_destroy(f->br);
  free(f);
}

int isa8888_dosfront_owns(const isa8888_dosfront *f, uint16_t port)
{
  return isa8888_owns_port(f->br, port) || (f->cfg.dma >= 0 && is_dma(port));
}

static uint8_t in8(isa8888_dosfront *f, uint16_t port)
{
  if (f->cfg.dma >= 0 && is_dma(port)) {
    ++f->st.dma_accesses;
    return dma_in(f, port);
  }
  return isa8888_owns_port(f->br, port) ? isa8888_io_read(f->br, port) : 0xFFu;
}

static void out8(isa8888_dosfront *f, uint16_t port, uint8_t val)
{
  if (f->cfg.dma >= 0 && is_dma(port)) {
    ++f->st.dma_accesses;
    dma_out(f, port, val);
  } else if (isa8888_owns_port(f->br, port)) {
    isa8888_io_write(f->br, port, val);
  }
}

static uint16_t in16(isa8888_dosfront *f, uint16_t port)
{
  uint8_t lo;
  if (isa8888_owns_port(f->br, port) && isa8888_owns_port(f->br, (uint16_t)(port + 1u)))
    return isa8888_io_read16(f->br, port);
  lo = in8(f, port);
  return (uint16_t)(lo | ((uint16_t)in8(f, (uint16_t)(port + 1u)) << 8));
}

static void out16(isa8888_dosfront *f, uint16_t port, uint16_t val)
{
  if (isa8888_owns_port(f->br, port) && isa8888_owns_port(f->br, (uint16_t)(port + 1u))) {
    isa8888_io_write16(f->br, port, val);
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
static void give(isa8888_dosfront *f)
{
  unsigned n, most;
  if (f->cfg.irq < 0 || f->in_irq)
    return;
  /* After a handler the card is asked again: with several voices the next
     event is often there already.  A few times at most, so a handler that
     does not acknowledge its card cannot hold the PC.  If the card still asks
     then, it is let alone for a while, longer each time: on a real ISA bus the
     line that stays up would be no interrupt at all.  Doom's sound library
     leaves an event like that for seconds, and its game stood nearly still
     with a call at each tick (simulation, 2026-12-26). */
  if (f->pending && f->again && (int32_t)(f->next - f->st.ticks) > 0)
    return;
  most = f->again > 1u ? 1u : 4u;
  for (n = 0; f->pending && n < most; ++n) {
    if (!f->env.irq_open(f->env.ctx, (unsigned)f->cfg.irq)) {
      ++f->st.irq_waits;
      return;
    }
    f->pending = 0;
    f->in_irq = 1;
    ++f->st.irqs;
    f->env.irq_call(f->env.ctx, (unsigned)f->cfg.irq);
    f->in_irq = 0;
    if (f->busy)
      return;
    f->busy = 1;
    isa8888_poll_irq(f->br);
    f->busy = 0;
  }
  if (!f->pending) {
    f->again = 0;
  } else if (n) {
    if (f->again < 5u)
      ++f->again;
    else
      ++f->st.irq_stays;
    f->next = f->st.ticks + (1u << (f->again - 1u));
  }
}

void isa8888_dosfront_tick(isa8888_dosfront *f)
{
  ++f->st.ticks;
  if (f->busy) {
    ++f->st.busy_ticks;
    return;
  }
  f->busy = 1;
  isa8888_tick(f->br);
  f->busy = 0;
  give(f);
}

int isa8888_dosfront_look(isa8888_dosfront *f)
{
  int r;
  if (f->busy || f->in_irq)
    return 2;
  f->busy = 1;
  r = isa8888_irq_look(f->br);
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
    give(f);
    if (f->pending)
      return 1;
    if (r != 1)
      return 0;
  }
  return 1;
}

isa8888_bridge *isa8888_dosfront_bridge(isa8888_dosfront *f) { return f->br; }

void isa8888_dosfront_get_stats(const isa8888_dosfront *f, isa8888_dosfront_stats *st) { *st = f->st; }
