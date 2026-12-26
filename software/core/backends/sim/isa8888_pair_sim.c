/* SPDX-License-Identifier: MIT */
/* Two simulated sound cards on one ISA8888.  See isa8888_pair_sim.h. */
#include "isa8888_pair_sim.h"

#include <string.h>

static isa8888_backend *who(isa8888_pair_sim *s, uint16_t port)
{
  return port >= s->sb_base && port < s->sb_base + 16u ? &s->sb : &s->gus;
}
/* What an access takes on a real card behind an ASM1083 (M93p, 2026-12-26). */
static void bus(isa8888_pair_sim *s, uint32_t us)
{
  if (s->bus && s->sb.spin_us)
    s->sb.spin_us(s->sb.ctx, us);
}
static int p_rd(void *c, uint16_t port, uint8_t *v)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  isa8888_backend *b = who(s, port);
  s->wrote = 0;
  bus(s, 7u);
  return b->port_read(b->ctx, port, v);
}
static int p_wr(void *c, uint16_t port, uint8_t v)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  isa8888_backend *b = who(s, port);
  if (s->armed == 3 && s->wrote)
    ++s->ww;
  s->wrote = 1;
  bus(s, 3u);
  return b->port_write(b->ctx, port, v);
}
static uint32_t p_size(void *c) { isa8888_pair_sim *s = (isa8888_pair_sim *)c; return s->sb.dma_buf_size(s->sb.ctx); }
static int p_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  return s->sb.dma_write(s->sb.ctx, off, d, n) != 0 ? -1 : s->gus.dma_write(s->gus.ctx, off, d, n);
}
static void check(isa8888_pair_sim *s, unsigned ch)
{
  if (s->armed || (ch != 1u && ch != 3u))
    ++s->bad_arm;
  if (s->wrote)
    ++s->bad_last;
}
static int p_arm(void *c, unsigned ch, uint32_t count, uint64_t deadline)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  isa8888_backend *b = ch == 1u ? &s->gus : &s->sb;
  int rc;
  check(s, ch);
  rc = b->ddma_arm_start(b->ctx, ch, count, deadline);
  if (rc == 0) {
    s->armed = (int)ch;
    ++*(ch == 1u ? &s->arms_gus : &s->arms_sb);
  }
  return rc;
}
static int p_ring(void *c, unsigned ch, uint32_t count)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  int rc;
  check(s, ch == 3u ? 3u : 0u);
  rc = s->sb.ddma_arm_ring(s->sb.ctx, ch, count);
  if (rc == 0) {
    s->armed = (int)ch;
    ++s->arms_sb;
  }
  return rc;
}
static int p_fin(void *c, int *gone)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  isa8888_backend *b = s->armed == 1 ? &s->gus : &s->sb;
  if (s->armed && s->wrote)
    ++s->bad_last;
  s->armed = 0;
  return b->ddma_finish(b->ctx, gone);
}
static uint64_t p_now(void *c) { isa8888_pair_sim *s = (isa8888_pair_sim *)c; return s->sb.now_us(s->sb.ctx); }
static void p_sleep(void *c, uint32_t ms) { isa8888_pair_sim *s = (isa8888_pair_sim *)c; s->sb.sleep_ms(s->sb.ctx, ms); }
static void p_spin(void *c, uint32_t us) { isa8888_pair_sim *s = (isa8888_pair_sim *)c; s->sb.spin_us(s->sb.ctx, us); }
static void p_stop(void *c)
{
  isa8888_pair_sim *s = (isa8888_pair_sim *)c;
  s->sb.stop_all(s->sb.ctx);
  s->gus.stop_all(s->gus.ctx);
}

void isa8888_pair_sim_open(isa8888_pair_sim *s, isa8888_backend *be)
{
  s->armed = s->wrote = 0;
  s->arms_sb = s->arms_gus = s->bad_arm = s->bad_last = s->ww = 0;
  memset(be, 0, sizeof(*be));
  be->ctx = s;
  be->port_read = p_rd;
  be->port_write = p_wr;
  be->dma_buf_size = p_size;
  be->dma_write = p_dw;
  be->ddma_arm_start = p_arm;
  be->ddma_arm_ring = p_ring;
  be->ddma_finish = p_fin;
  be->now_us = p_now;
  be->sleep_ms = p_sleep;
  be->spin_us = p_spin;
  be->stop_all = p_stop;
}
