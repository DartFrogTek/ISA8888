/* SPDX-License-Identifier: MIT */
/* Two sound cards on one ISA8888.  See isa8888_pair.h. */
#include "isa8888_pair.h"

#include <stdlib.h>
#include <string.h>

#define PR_SLOW_US 20000u /* a guard read this slow: stop */
#define PR_GAP_US  10000u /* off the bus between a guard read and the Sound Blaster's arm or finish (rule 6) */

#define PR_WAIT_MAX 1000u /* longest wait taken from base port reads, us */

#define PEND_VOICE 1 /* selects and a low data byte the card has not seen yet */
#define PEND_REG   2
#define PEND_LOW   4

enum { ARMED_NONE, ARMED_SB, ARMED_GUS };

struct isa8888_pair {
  isa8888_backend raw;
  uint16_t gus_stat;   /* the UltraSound's IRQ status port */
  uint32_t pace_us;
  uint32_t wait_us;    /* base port reads kept off the bus since the last access */
  uint8_t base_v;      /* what the base port reads as */
  int armed;
  int wrote;           /* the last card access was a write */
  uint64_t t_last;     /* its time */
  /* The UltraSound while the Sound Blaster's DMA runs; -1 = not known. */
  int pend;
  int voice, reg;      /* as the program selected them */
  uint8_t low;
  int card_voice;
  int32_t freq[32];    /* register 01h of each voice */
  isa8888_pair_stats st;
};

static void forget(isa8888_pair *p)
{
  unsigned i;
  p->voice = p->reg = p->card_voice = -1;
  for (i = 0; i < 32u; ++i)
    p->freq[i] = -1;
}

static uint64_t now(isa8888_pair *p) { return p->raw.now_us(p->raw.ctx); }
static void spin(isa8888_pair *p, uint32_t us)
{
  if (p->raw.spin_us)
    p->raw.spin_us(p->raw.ctx, us);
  else
    p->raw.sleep_ms(p->raw.ctx, (us + 999u) / 1000u);
}

static void b_stop(void *c)
{
  isa8888_pair *p = (isa8888_pair *)c;
  if (p->st.stopped)
    return;
  p->st.stopped = 1;
  p->armed = ARMED_NONE;
  if (p->raw.stop_all)
    p->raw.stop_all(p->raw.ctx);
}

static int rd(isa8888_pair *p, uint16_t port, uint8_t *v)
{
  int rc;
  if (p->st.stopped)
    return -1;
  rc = p->raw.port_read(p->raw.ctx, port, v);
  if (rc == 0)
    p->wrote = 0;
  p->t_last = now(p);
  return rc;
}
static int wr(isa8888_pair *p, uint16_t port, uint8_t v)
{
  int rc;
  if (p->st.stopped)
    return -1;
  if (p->armed == ARMED_SB && p->wrote)
    ++p->st.ww_during_sb;
  rc = p->raw.port_write(p->raw.ctx, port, v);
  p->wrote = 1;
  p->t_last = now(p);
  return rc;
}

/* A read of the UltraSound's IRQ status if a card write came last. */
static int guard(isa8888_pair *p, uint32_t gap)
{
  uint8_t v;
  uint64_t t0;
  if (!p->wrote)
    return 0;
  t0 = now(p);
  ++p->st.guard_reads;
  if (rd(p, p->gus_stat, &v) != 0 ||
      (p->t_last - t0 >= PR_SLOW_US && (!p->raw.was_slow || p->raw.was_slow(p->raw.ctx)))) {
    b_stop(p);
    return -1;
  }
  if (gap)
    spin(p, gap);
  return 0;
}

static int arm(isa8888_pair *p, int who, unsigned ch, uint32_t count, uint64_t deadline, int ring)
{
  int rc;
  if (p->st.stopped || p->armed != ARMED_NONE || guard(p, who == ARMED_SB ? PR_GAP_US : 0u))
    return -1;
  rc = ring ? p->raw.ddma_arm_ring(p->raw.ctx, ch, count) : p->raw.ddma_arm_start(p->raw.ctx, ch, count, deadline);
  if (rc == 0) {
    p->armed = who;
    if (who == ARMED_SB)
      forget(p);
  }
  return rc;
}

/* A finish by the side that has nothing armed would end the other's transfer. */
static int finish(isa8888_pair *p, int who, int *gone)
{
  int rc, g = 0;
  if (gone)
    *gone = 0;
  if (p->st.stopped)
    return -1;
  if (p->armed != who)
    return 0;
  if (guard(p, who == ARMED_SB ? PR_GAP_US : 0u))
    return -1;
  rc = p->raw.ddma_finish(p->raw.ctx, &g);
  if (gone)
    *gone = g;
  p->armed = ARMED_NONE;
  if (rc != 0 || g)
    b_stop(p); /* the IT8888 does not answer: nothing more from either side */
  return rc;
}

/* ---- both ---- */

static uint64_t b_now(void *c) { return now((isa8888_pair *)c); }
static void b_sleep(void *c, uint32_t ms) { isa8888_pair *p = (isa8888_pair *)c; p->raw.sleep_ms(p->raw.ctx, ms); }
static void b_spin(void *c, uint32_t us) { spin((isa8888_pair *)c, us); }
static int b_was_slow(void *c) { isa8888_pair *p = (isa8888_pair *)c; return p->raw.was_slow(p->raw.ctx); }
static uint32_t b_size(void *c) { isa8888_pair *p = (isa8888_pair *)c; return p->raw.dma_buf_size(p->raw.ctx); }
static void b_fin_info(void *c, uint32_t *retries, uint32_t *cfg54, uint32_t *cmdstat)
{
  isa8888_pair *p = (isa8888_pair *)c;
  p->raw.finish_info(p->raw.ctx, retries, cfg54, cmdstat);
}

/* ---- the Sound Blaster ---- */

static int s_rd(void *c, uint16_t port, uint8_t *v) { return rd((isa8888_pair *)c, port, v); }
static int s_wr(void *c, uint16_t port, uint8_t v) { return wr((isa8888_pair *)c, port, v); }
static int s_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  isa8888_pair *p = (isa8888_pair *)c;
  return p->st.stopped || p->armed == ARMED_GUS ? -1 : p->raw.dma_write(p->raw.ctx, off, d, n);
}
static int s_arm(void *c, unsigned ch, uint32_t count, uint64_t deadline)
{
  return arm((isa8888_pair *)c, ARMED_SB, ch, count, deadline, 0);
}
static int s_ring(void *c, unsigned ch, uint32_t count) { return arm((isa8888_pair *)c, ARMED_SB, ch, count, 0, 1); }
static int s_fin(void *c, int *gone) { return finish((isa8888_pair *)c, ARMED_SB, gone); }
static const char *s_ring_path(void *c) { isa8888_pair *p = (isa8888_pair *)c; return p->raw.ddma_ring_path(p->raw.ctx); }

/* ---- the UltraSound ---- */

static void g_enter(isa8888_pair *p)
{
  uint64_t dt;
  uint32_t gap = p->wait_us > p->pace_us ? p->wait_us : p->pace_us;
  p->wait_us = 0;
  if (p->armed != ARMED_SB)
    return;
  ++p->st.gus_during_sb;
  dt = now(p) - p->t_last;
  if (dt < gap) {
    ++p->st.paced;
    spin(p, (uint32_t)(gap - dt));
  }
}
static int g_out(isa8888_pair *p, uint16_t port, uint8_t v)
{
  uint8_t s;
  int rc;
  g_enter(p);
  if (p->armed != ARMED_SB)
    return wr(p, port, v);
  if (p->wrote && guard(p, 0))
    return -1;
  ++p->st.gus_writes_during_sb;
  rc = wr(p, port, v);
  return rc != 0 ? rc : rd(p, p->gus_stat, &s);
}
/* What the card has not seen yet, in the program's order. */
static int g_flush(isa8888_pair *p)
{
  uint16_t base = (uint16_t)(p->gus_stat - 6u);
  int pend = p->pend;
  p->pend = 0;
  if ((pend & PEND_VOICE) && p->voice != p->card_voice) {
    if (g_out(p, (uint16_t)(base + 0x102u), (uint8_t)p->voice) != 0)
      return -1;
    p->card_voice = p->voice;
  }
  if ((pend & PEND_REG) && g_out(p, (uint16_t)(base + 0x103u), (uint8_t)p->reg) != 0)
    return -1;
  if ((pend & PEND_LOW) && g_out(p, (uint16_t)(base + 0x104u), p->low) != 0)
    return -1;
  return 0;
}
static int g_rd(void *c, uint16_t port, uint8_t *v)
{
  isa8888_pair *p = (isa8888_pair *)c;
  int rc;
  if (port == (uint16_t)(p->gus_stat - 6u) && p->armed == ARMED_SB && !p->st.stopped) {
    ++p->st.empty_reads;
    if (p->wait_us < PR_WAIT_MAX)
      ++p->wait_us;
    *v = p->base_v;
    return 0;
  }
  if (port != p->gus_stat && p->pend && g_flush(p) != 0)
    return -1;
  g_enter(p);
  rc = rd(p, port, v);
  if (rc == 0 && port == (uint16_t)(p->gus_stat - 6u))
    p->base_v = *v;
  return rc;
}
static int g_wr(void *c, uint16_t port, uint8_t v)
{
  isa8888_pair *p = (isa8888_pair *)c;
  unsigned off = (unsigned)(port - (p->gus_stat - 6u));
  int32_t f;
  int rc;
  if (p->st.stopped)
    return -1;
  if (p->armed != ARMED_SB)
    return p->pend && g_flush(p) != 0 ? -1 : g_out(p, port, v);
  if ((off == 0x102u || off == 0x103u) && (p->pend & PEND_LOW) && g_flush(p) != 0)
    return -1;
  if (off == 0x102u) {
    p->voice = v;
    p->pend |= PEND_VOICE;
    return 0;
  }
  if (off == 0x103u) {
    p->reg = v;
    p->pend |= PEND_REG;
    return 0;
  }
  if (off == 0x104u && p->reg == 0x01) {
    p->low = v;
    p->pend |= PEND_LOW;
    return 0;
  }
  if (off == 0x105u && p->reg == 0x01 && p->voice >= 0 && p->voice < 32) {
    f = (p->pend & PEND_LOW) ? (int32_t)((unsigned)v << 8 | p->low) : -1;
    if (f >= 0 && f == p->freq[p->voice]) {
      p->pend &= ~PEND_LOW;
      ++p->st.same_freq;
      return 0;
    }
    p->freq[p->voice] = -1;
    if (g_flush(p) != 0 || g_out(p, port, v) != 0)
      return -1;
    p->freq[p->voice] = f;
    return 0;
  }
  if (g_flush(p) != 0)
    return -1;
  rc = g_out(p, port, v);
  if (off == 0x105u && (p->reg == 0x4C || p->reg < 0)) { /* a reset of the GF1 */
    int voice = p->voice, reg = p->reg;
    forget(p);
    p->voice = voice;
    p->reg = reg;
  }
  return rc;
}
static int g_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  isa8888_pair *p = (isa8888_pair *)c;
  return p->st.stopped || p->armed == ARMED_SB ? -1 : p->raw.dma_write(p->raw.ctx, off, d, n);
}
static int g_arm(void *c, unsigned ch, uint32_t count, uint64_t deadline)
{
  isa8888_pair *p = (isa8888_pair *)c;
  int rc = p->pend && g_flush(p) != 0 ? -1 : arm(p, ARMED_GUS, ch, count, deadline, 0);
  if (rc == 0)
    ++p->st.gus_uploads;
  return rc;
}
static int g_fin(void *c, int *gone) { return finish((isa8888_pair *)c, ARMED_GUS, gone); }
static int g_busy(void *c) { return ((isa8888_pair *)c)->armed == ARMED_SB; }

int isa8888_pair_open(isa8888_pair **out, const isa8888_backend *raw, uint16_t gus_base, uint32_t pace_us,
                      isa8888_backend *sb, isa8888_backend *gus)
{
  isa8888_pair *p;
  *out = NULL;
  if (!raw->dma_buf_size || !raw->dma_write || !raw->ddma_arm_start || !raw->ddma_arm_ring || !raw->ddma_finish)
    return -1;
  p = (isa8888_pair *)calloc(1, sizeof(*p));
  if (!p)
    return -1;
  p->raw = *raw;
  p->gus_stat = (uint16_t)(gus_base + 6u);
  p->pace_us = pace_us ? pace_us : 20u;
  forget(p);

  memset(sb, 0, sizeof(*sb));
  sb->ctx = p;
  sb->port_read = s_rd;
  sb->port_write = s_wr;
  sb->dma_buf_size = b_size;
  sb->dma_write = s_dw;
  sb->ddma_arm_start = s_arm;
  sb->ddma_arm_ring = s_ring;
  sb->ddma_finish = s_fin;
  sb->ddma_ring_path = raw->ddma_ring_path ? s_ring_path : NULL;
  sb->finish_info = raw->finish_info ? b_fin_info : NULL;
  sb->now_us = b_now;
  sb->sleep_ms = b_sleep;
  sb->spin_us = b_spin;
  sb->stop_all = b_stop;
  sb->was_slow = raw->was_slow ? b_was_slow : NULL;

  *gus = *sb; /* no wide or batched writes: each one gets its read while the ring runs */
  gus->port_read = g_rd;
  gus->port_write = g_wr;
  gus->dma_write = g_dw;
  gus->ddma_arm_start = g_arm;
  gus->ddma_arm_ring = NULL;
  gus->ddma_ring_path = NULL;
  gus->ddma_finish = g_fin;
  gus->dma_busy = g_busy;
  *out = p;
  return 0;
}

int isa8888_pair_sb_runs(const isa8888_pair *p) { return p->armed == ARMED_SB; }
void isa8888_pair_close(isa8888_pair *p) { free(p); }
void isa8888_pair_get_stats(const isa8888_pair *p, isa8888_pair_stats *st) { *st = p->st; }
