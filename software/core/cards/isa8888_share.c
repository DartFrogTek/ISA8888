/* SPDX-License-Identifier: MIT */
/* Two cards on one ISA8888.  See isa8888_share.h. */
#include "isa8888_share.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SH_SLOW_US   20000u     /* a guard read this slow: stop */
#define SH_HOLD_US   5000u      /* the card waits at most this long for the FDC command */
#define SH_GIVEUP_US 30000000u  /* a turn that never ends */
#define SH_KEEP_US   50000u     /* the turn after a track is kept this long for an upload that waits */
#define SH_MSR       4u
#define SH_GFX_PIECE 8u         /* writes; about 50 us on the bus */
#define SH_QUIET_US  30u        /* the PicoGFX lets a run of accesses of another card end first... */
#define SH_YIELD_US  1000u      /* ... but waits no longer than this */
#define SH_MEM_PIECE 16u        /* bytes; a multiple of every access width */

enum { TURN_NONE, TURN_CARD, TURN_FDC };
enum { LAST_NONE, LAST_CARD_RD, LAST_CARD_WR, LAST_FDC_RD, LAST_FDC_WR };

struct isa8888_share {
  isa8888_backend raw;
  isa8888_share_opts o;
  uint32_t card_buf;           /* the card's part of the buffer, from offset 0 */
  /* all below: under the lock, except fdc_waited, net_waited and gfx_waited */
  int turn;
  int fdc_wants;               /* the floppy waits: no new turn for the card */
  int card_next;               /* an upload that waits (c_ready) has the next turn */
  int card_asked;              /* ... since t_asked */
  uint64_t t_asked, t_kept;
  int hold;                    /* floppy armed, its FDC command not sent yet */
  uint64_t t_arm, t_last;
  uint64_t t_other;            /* the last access of any card but the PicoGFX */
  int last;
  int stopped;
  uint32_t fin_retries, fin_cfg54, fin_cmdstat; /* the card's last finish */
  uint64_t fdc_waited;         /* us; the floppy side only (one thread at a time) */
  uint64_t net_waited;         /* us; the third card's side only */
  uint64_t gfx_waited;         /* us; the PicoGFX's side only */
  isa8888_share_stats st;
};

static void lk(isa8888_share *s) { s->o.lock(s->o.lock_ctx); }
static void ul(isa8888_share *s) { s->o.unlock(s->o.lock_ctx); }
static uint64_t raw_now(isa8888_share *s) { return s->raw.now_us(s->raw.ctx); }

static void stop_locked(isa8888_share *s)
{
  if (s->stopped)
    return;
  s->stopped = 1;
  s->st.stopped = 1;
  s->turn = TURN_NONE;
  s->hold = 0;
  if (s->raw.stop_all)
    s->raw.stop_all(s->raw.ctx);
}

static void touched(isa8888_share *s, int last)
{
  s->last = last;
  s->t_last = raw_now(s);
}

/* While the floppy's DMA runs: some time off the bus since the last access. */
static int pace(isa8888_share *s)
{
  uint64_t dt;
  if (s->turn != TURN_FDC || !s->raw.spin_us)
    return 0;
  dt = raw_now(s) - s->t_last;
  if (dt >= s->o.pace_us)
    return 0;
  s->raw.spin_us(s->raw.ctx, (uint32_t)(s->o.pace_us - dt));
  return 1;
}

/* An FDC MSR read: harmless at any time, and never a write as the last access. */
static int guard_read(isa8888_share *s)
{
  uint8_t v;
  uint64_t t0;
  int rc;
  pace(s);
  t0 = raw_now(s);
  rc = s->raw.port_read(s->raw.ctx, (uint16_t)(s->o.fdc_base + SH_MSR), &v);
  ++s->st.guard_reads;
  touched(s, LAST_FDC_RD);
  if (rc != 0 || (s->t_last - t0 >= SH_SLOW_US && (!s->raw.was_slow || s->raw.was_slow(s->raw.ctx)))) {
    stop_locked(s);
    return -1;
  }
  return 0;
}

/* ---- the card's side ---- */

/* Takes the lock for one port access; -1 = stopped, not locked. */
static int card_enter(isa8888_share *s)
{
  lk(s);
  while (!s->stopped && s->turn == TURN_FDC && s->hold && raw_now(s) - s->t_arm < SH_HOLD_US) {
    ul(s);
    if (s->raw.spin_us)
      s->raw.spin_us(s->raw.ctx, 20);
    else
      s->raw.sleep_ms(s->raw.ctx, 1);
    lk(s);
  }
  if (s->stopped) {
    ul(s);
    return -1;
  }
  if (s->turn == TURN_FDC) {
    ++s->st.card_during_fdc;
    if (pace(s))
      ++s->st.paced;
  }
  return 0;
}
static int card_leave(isa8888_share *s, int rc, int last)
{
  touched(s, last);
  s->t_other = s->t_last;
  ul(s);
  return rc;
}

static int c_rd(void *c, uint16_t p, uint8_t *v)
{
  isa8888_share *s = (isa8888_share *)c;
  return card_enter(s) ? -1 : card_leave(s, s->raw.port_read(s->raw.ctx, p, v), LAST_CARD_RD);
}
static int c_wr(void *c, uint16_t p, uint8_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  return card_enter(s) ? -1 : card_leave(s, s->raw.port_write(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int c_rd16(void *c, uint16_t p, uint16_t *v)
{
  isa8888_share *s = (isa8888_share *)c;
  return card_enter(s) ? -1 : card_leave(s, s->raw.port_read16(s->raw.ctx, p, v), LAST_CARD_RD);
}
static int c_wr16(void *c, uint16_t p, uint16_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  return card_enter(s) ? -1 : card_leave(s, s->raw.port_write16(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int c_wr32(void *c, uint16_t p, uint32_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  return card_enter(s) ? -1 : card_leave(s, s->raw.port_write32(s->raw.ctx, p, v), LAST_CARD_WR);
}

/* One driver call, or single paced writes while the floppy's DMA runs. */
static int c_batch(void *c, const isa8888_port_op *ops, unsigned n)
{
  isa8888_share *s = (isa8888_share *)c;
  unsigned i;
  int rc;
  if (n == 0)
    return 0;
  lk(s);
  if (s->turn != TURN_FDC) {
    if (s->stopped) {
      ul(s);
      return -1;
    }
    return card_leave(s, s->raw.port_batch(s->raw.ctx, ops, n), LAST_CARD_WR);
  }
  ul(s);
  for (i = 0; i < n; ++i) {
    const isa8888_port_op *o = &ops[i];
    if (o->width == 1)
      rc = c_wr(s, o->port, (uint8_t)o->value);
    else if (o->width == 2 && s->raw.port_write16)
      rc = c_wr16(s, o->port, (uint16_t)o->value);
    else if (o->width == 4 && s->raw.port_write32)
      rc = c_wr32(s, o->port, o->value);
    else
      rc = -1;
    if (rc != 0)
      return rc;
  }
  return 0;
}

static uint32_t c_size(void *c) { return ((isa8888_share *)c)->card_buf; }
static int c_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  isa8888_share *s = (isa8888_share *)c;
  int rc = -1;
  if (off > s->card_buf || n > s->card_buf - off)
    return -1;
  lk(s);
  if (!s->stopped)
    rc = s->raw.dma_write(s->raw.ctx, off, d, n);
  ul(s);
  return rc;
}

static int c_arm(void *c, unsigned ch, uint32_t count, uint64_t deadline)
{
  isa8888_share *s = (isa8888_share *)c;
  uint64_t t0 = raw_now(s), dt;
  int rc, waited = 0;
  if (count > s->card_buf)
    return -1;
  lk(s);
  while (!s->stopped && (s->turn != TURN_NONE || (s->fdc_wants && !s->card_next))) {
    ul(s);
    waited = 1;
    s->raw.sleep_ms(s->raw.ctx, 1);
    lk(s);
    if (raw_now(s) - t0 > SH_GIVEUP_US)
      stop_locked(s);
  }
  dt = raw_now(s) - t0;
  if ((waited || s->card_asked) && !s->stopped) {
    uint64_t w = s->card_asked ? raw_now(s) - s->t_asked : dt;
    ++s->st.card_waits;
    s->st.card_wait_ms += w / 1000u;
    if (w / 1000u > s->st.card_wait_max_ms)
      s->st.card_wait_max_ms = (uint32_t)(w / 1000u);
  }
  s->card_next = s->card_asked = 0;
  if (s->stopped || ((s->last == LAST_FDC_WR || s->last == LAST_CARD_WR) && guard_read(s))) {
    ul(s);
    return -1;
  }
  rc = s->raw.ddma_arm_start(s->raw.ctx, ch, count, deadline ? deadline + dt : 0);
  if (rc == 0) {
    s->turn = TURN_CARD;
    ++s->st.card_turns;
  }
  ul(s);
  return rc;
}

/* Would an arm wait?  Then it has the turn after this track. */
static int c_ready(void *c)
{
  isa8888_share *s = (isa8888_share *)c;
  int ready;
  lk(s);
  ready = s->stopped || (s->turn == TURN_NONE && (!s->fdc_wants || s->card_next));
  if (ready || s->turn == TURN_FDC)
    s->card_next = 1; /* else the floppy waits for the last upload: it is next */
  s->t_kept = raw_now(s);
  if (!ready && !s->card_asked) {
    s->card_asked = 1;
    s->t_asked = s->t_kept;
  }
  ul(s);
  return ready;
}

/* The end of a turn.  A finish without the turn would end the other side's
   transfer: nothing to do then. */
static int finish(isa8888_share *s, int turn, int *gone)
{
  int rc, g = 0;
  if (gone)
    *gone = 0;
  if (s->stopped)
    return -1;
  if (s->turn != turn)
    return 0;
  if (turn == TURN_FDC && s->last != LAST_FDC_RD && guard_read(s))
    return -1;
  rc = s->raw.ddma_finish(s->raw.ctx, &g);
  if (gone)
    *gone = g;
  s->turn = TURN_NONE;
  s->hold = 0;
  s->t_kept = raw_now(s);
  if (rc != 0 || g)
    stop_locked(s); /* the IT8888 does not answer: nothing more from either side */
  return rc;
}
static int c_fin(void *c, int *gone)
{
  isa8888_share *s = (isa8888_share *)c;
  int rc;
  lk(s);
  rc = finish(s, TURN_CARD, gone);
  if (rc == 0 && s->raw.finish_info)
    s->raw.finish_info(s->raw.ctx, &s->fin_retries, &s->fin_cfg54, &s->fin_cmdstat);
  ul(s);
  return rc;
}
static void c_fin_info(void *c, uint32_t *retries, uint32_t *cfg54, uint32_t *cmdstat)
{
  isa8888_share *s = (isa8888_share *)c;
  lk(s);
  *retries = s->fin_retries;
  *cfg54 = s->fin_cfg54;
  *cmdstat = s->fin_cmdstat;
  ul(s);
}

/* ---- both ---- */

static uint64_t b_now(void *c) { return raw_now((isa8888_share *)c); }
static void b_sleep(void *c, uint32_t ms) { isa8888_share *s = (isa8888_share *)c; s->raw.sleep_ms(s->raw.ctx, ms); }
static void b_spin(void *c, uint32_t us) { isa8888_share *s = (isa8888_share *)c; s->raw.spin_us(s->raw.ctx, us); }
static int b_was_slow(void *c) { isa8888_share *s = (isa8888_share *)c; return s->raw.was_slow(s->raw.ctx); }
static void b_stop(void *c)
{
  isa8888_share *s = (isa8888_share *)c;
  lk(s);
  stop_locked(s);
  ul(s);
}

/* ---- the third card's side ---- */

static uint64_t n_now(void *c) { isa8888_share *s = (isa8888_share *)c; return raw_now(s) - s->net_waited; }

/* Takes the lock for one port access; -1 = stopped, not locked. */
static int net_enter(isa8888_share *s)
{
  uint64_t t0 = raw_now(s);
  int waited = 0;
  lk(s);
  while (!s->stopped && s->turn == TURN_CARD) {
    waited = 1;
    ul(s);
    s->raw.sleep_ms(s->raw.ctx, 1);
    lk(s);
    if (raw_now(s) - t0 > SH_GIVEUP_US)
      stop_locked(s);
  }
  s->st.net_waits += (uint32_t)waited;
  while (!s->stopped && s->turn == TURN_FDC && s->hold && raw_now(s) - s->t_arm < SH_HOLD_US) {
    ul(s);
    if (s->raw.spin_us)
      s->raw.spin_us(s->raw.ctx, 20);
    else
      s->raw.sleep_ms(s->raw.ctx, 1);
    lk(s);
  }
  if (!s->stopped && s->turn == TURN_FDC) {
    ++s->st.net_during_fdc;
    pace(s);
  }
  s->net_waited += raw_now(s) - t0;
  if (s->stopped) {
    ul(s);
    return -1;
  }
  ++s->st.net_accesses;
  return 0;
}
static int n_rd(void *c, uint16_t p, uint8_t *v)
{
  isa8888_share *s = (isa8888_share *)c;
  return net_enter(s) ? -1 : card_leave(s, s->raw.port_read(s->raw.ctx, p, v), LAST_CARD_RD);
}
static int n_wr(void *c, uint16_t p, uint8_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  return net_enter(s) ? -1 : card_leave(s, s->raw.port_write(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int n_rd16(void *c, uint16_t p, uint16_t *v)
{
  isa8888_share *s = (isa8888_share *)c;
  return net_enter(s) ? -1 : card_leave(s, s->raw.port_read16(s->raw.ctx, p, v), LAST_CARD_RD);
}
static int n_wr16(void *c, uint16_t p, uint16_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  return net_enter(s) ? -1 : card_leave(s, s->raw.port_write16(s->raw.ctx, p, v), LAST_CARD_WR);
}
/* A video card's writes come up to 1 KB per call.  While a track comes in they
   go out in pieces, so the bus is not taken for long. */
static int n_mem(isa8888_share *s, uint32_t a, unsigned w, const uint8_t *in, uint8_t *out, uint32_t n)
{
  while (n) {
    uint32_t k = n;
    int rc;
    if (net_enter(s))
      return -1;
    if (s->turn == TURN_FDC && k > SH_MEM_PIECE)
      k = SH_MEM_PIECE;
    rc = in ? s->raw.mem_write(s->raw.ctx, a, w, in, k) : s->raw.mem_read(s->raw.ctx, a, w, out, k);
    card_leave(s, rc, in ? LAST_CARD_WR : LAST_CARD_RD);
    if (rc != 0)
      return rc;
    a += k;
    n -= k;
    if (in) in += k; else out += k;
  }
  return 0;
}
static int n_mrd(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  isa8888_share *s = (isa8888_share *)c;
  return n_mem(s, a, w, NULL, d, n);
}
static int n_mwr(void *c, uint32_t a, unsigned w, const uint8_t *d, uint32_t n)
{
  isa8888_share *s = (isa8888_share *)c;
  return n_mem(s, a, w, d, NULL, n);
}
static int n_busy(void *c)
{
  isa8888_share *s = (isa8888_share *)c;
  int b;
  lk(s);
  b = !s->stopped && s->turn == TURN_CARD;
  ul(s);
  return b;
}

/* ---- the PicoGFX's side: another thread, last in line ---- */

static void lk_low(isa8888_share *s) { (s->o.lock_low ? s->o.lock_low : s->o.lock)(s->o.lock_ctx); }
static uint64_t g_now(void *c) { isa8888_share *s = (isa8888_share *)c; return raw_now(s) - s->gfx_waited; }

/* Takes the lock for one driver call; -1 = stopped, not locked. */
static int gfx_enter(isa8888_share *s)
{
  const uint64_t t0 = raw_now(s);
  int waited = 0, yielded = 0;
  lk_low(s);
  while (!s->stopped) {
    uint64_t t = raw_now(s);
    uint32_t us;
    if (s->turn == TURN_CARD) {
      if (t - t0 > SH_GIVEUP_US) {
        stop_locked(s);
        break;
      }
      waited = 1;
      us = 1000;
    } else if (s->turn == TURN_FDC && s->hold && t - s->t_arm < SH_HOLD_US)
      us = 20;
    else if (!waited && s->turn == TURN_NONE && t - s->t_other < SH_QUIET_US && t - t0 < SH_YIELD_US) {
      yielded = 1;
      us = 5;
    } else
      break;
    ul(s);
    if (us < 1000u && s->raw.spin_us)
      s->raw.spin_us(s->raw.ctx, us);
    else
      s->raw.sleep_ms(s->raw.ctx, 1);
    lk_low(s);
  }
  if (!s->stopped && s->turn == TURN_FDC) {
    ++s->st.gfx_during_fdc;
    pace(s);
  }
  {
    uint64_t w = raw_now(s) - t0;
    s->gfx_waited += w;
    if (waited) {
      ++s->st.gfx_waits;
      if (w / 1000u > s->st.gfx_wait_max_ms)
        s->st.gfx_wait_max_ms = (uint32_t)(w / 1000u);
    }
  }
  s->st.gfx_yields += (uint32_t)yielded;
  if (s->stopped) {
    ul(s);
    return -1;
  }
  ++s->st.gfx_calls;
  return 0;
}
static int gfx_leave(isa8888_share *s, uint64_t t0, int rc, int last)
{
  touched(s, last);
  if (s->t_last - t0 >= SH_SLOW_US && (!s->raw.was_slow || s->raw.was_slow(s->raw.ctx))) {
    stop_locked(s);
    rc = -1;
  }
  ul(s);
  return rc;
}
static int g_rd(void *c, uint16_t p, uint8_t *v)
{
  isa8888_share *s = (isa8888_share *)c;
  uint64_t t;
  if (gfx_enter(s))
    return -1;
  t = raw_now(s);
  return gfx_leave(s, t, s->raw.port_read(s->raw.ctx, p, v), LAST_CARD_RD);
}
static int g_wr(void *c, uint16_t p, uint8_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  uint64_t t;
  if (gfx_enter(s))
    return -1;
  t = raw_now(s);
  return gfx_leave(s, t, s->raw.port_write(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int g_wr16(void *c, uint16_t p, uint16_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  uint64_t t;
  if (gfx_enter(s))
    return -1;
  t = raw_now(s);
  return gfx_leave(s, t, s->raw.port_write16(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int g_wr32(void *c, uint16_t p, uint32_t v)
{
  isa8888_share *s = (isa8888_share *)c;
  uint64_t t;
  if (gfx_enter(s))
    return -1;
  t = raw_now(s);
  return gfx_leave(s, t, s->raw.port_write32(s->raw.ctx, p, v), LAST_CARD_WR);
}
static int g_batch(void *c, const isa8888_port_op *ops, unsigned n)
{
  isa8888_share *s = (isa8888_share *)c;
  while (n) {
    unsigned k;
    uint64_t t;
    int rc;
    if (gfx_enter(s))
      return -1;
    k = s->turn == TURN_FDC ? 1u : n < SH_GFX_PIECE ? n : SH_GFX_PIECE;
    t = raw_now(s);
    rc = gfx_leave(s, t, s->raw.port_batch(s->raw.ctx, ops, k), LAST_CARD_WR);
    if (rc != 0)
      return rc;
    ops += k;
    n -= k;
  }
  return 0;
}

/* ---- the floppy's side ---- */

static uint64_t f_now(void *c) { isa8888_share *s = (isa8888_share *)c; return raw_now(s) - s->fdc_waited; }

/* Takes the lock once no upload runs, and for an arm none waits for its turn;
   -1 = stopped, not locked. */
static int fdc_enter(isa8888_share *s, int arm)
{
  uint64_t t0 = raw_now(s);
  int waited = 0;
  lk(s);
  while (!s->stopped && (s->turn == TURN_CARD ||
                         (arm && s->card_next && raw_now(s) - s->t_kept < SH_KEEP_US))) {
    s->fdc_wants = 1;
    waited = 1;
    ul(s);
    s->raw.sleep_ms(s->raw.ctx, 1);
    lk(s);
    if (raw_now(s) - t0 > SH_GIVEUP_US)
      stop_locked(s);
  }
  s->fdc_wants = 0;
  if (arm)
    s->card_next = 0;
  s->st.fdc_waits += (uint32_t)waited;
  s->fdc_waited += raw_now(s) - t0;
  if (s->stopped) {
    ul(s);
    return -1;
  }
  return 0;
}

static int f_io(isa8888_share *s, int wr, uint16_t p, uint8_t *v)
{
  int rc;
  if (fdc_enter(s, 0))
    return -1;
  rc = wr ? s->raw.port_write(s->raw.ctx, p, *v) : s->raw.port_read(s->raw.ctx, p, v);
  touched(s, wr ? LAST_FDC_WR : LAST_FDC_RD);
  ul(s);
  return rc;
}
static int f_rd(void *c, uint16_t p, uint8_t *v) { return f_io((isa8888_share *)c, 0, p, v); }
static int f_wr(void *c, uint16_t p, uint8_t v) { return f_io((isa8888_share *)c, 1, p, &v); }

static uint32_t f_size(void *c) { (void)c; return ISA8888_SHARE_FDC_BUF; }
static uint32_t f_off(void *c, uint32_t n) { (void)c; return n && n <= ISA8888_SHARE_FDC_BUF ? 0u : 0xFFFFFFFFu; }
static int f_buf(isa8888_share *s, uint32_t off, const uint8_t *in, uint8_t *out, uint32_t n)
{
  int rc = -1;
  if (off > ISA8888_SHARE_FDC_BUF || n > ISA8888_SHARE_FDC_BUF - off)
    return -1;
  lk(s);
  if (!s->stopped)
    rc = in ? s->raw.dma_write(s->raw.ctx, s->card_buf + off, in, n)
            : s->raw.dma_read(s->raw.ctx, s->card_buf + off, out, n);
  ul(s);
  return rc;
}
static int f_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n) { return f_buf((isa8888_share *)c, off, d, NULL, n); }
static int f_dr(void *c, uint32_t off, uint8_t *d, uint32_t n) { return f_buf((isa8888_share *)c, off, NULL, d, n); }

static int f_arm(isa8888_share *s, int to_isa, unsigned ch, uint32_t off, uint32_t count, uint64_t deadline)
{
  int rc;
  if (off > ISA8888_SHARE_FDC_BUF || count > ISA8888_SHARE_FDC_BUF - off || fdc_enter(s, 1))
    return -1;
  if (s->last != LAST_FDC_RD && guard_read(s)) {
    ul(s);
    return -1;
  }
  if (deadline)
    deadline += s->fdc_waited; /* from the floppy's clock to the real one */
  rc = (to_isa ? s->raw.ddma_arm_write : s->raw.ddma_arm_read)(s->raw.ctx, ch, s->card_buf + off, count, deadline);
  if (rc == 0) {
    s->turn = TURN_FDC;
    s->hold = 1;
    s->t_arm = raw_now(s);
    ++s->st.fdc_turns;
  }
  ul(s);
  return rc;
}
static int f_arm_rd(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl) { return f_arm((isa8888_share *)c, 0, ch, off, n, dl); }
static int f_arm_wr(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl) { return f_arm((isa8888_share *)c, 1, ch, off, n, dl); }
static int f_fin(void *c, int *gone)
{
  isa8888_share *s = (isa8888_share *)c;
  int rc;
  lk(s);
  rc = finish(s, TURN_FDC, gone);
  ul(s);
  return rc;
}

/* The floppy's first sleep after an arm: its command is in the FDC. */
static void f_sleep(void *c, uint32_t ms)
{
  isa8888_share *s = (isa8888_share *)c;
  lk(s);
  s->hold = 0;
  ul(s);
  s->raw.sleep_ms(s->raw.ctx, ms);
}

/* ---- public ---- */

int isa8888_share_open(isa8888_share **out, const isa8888_backend *raw, const isa8888_share_opts *o,
                       isa8888_backend *card, isa8888_backend *fdc, char *err, size_t errlen)
{
  isa8888_share *s;
  uint32_t size;
  *out = NULL;
  if (!raw->port_read || !raw->port_write || !raw->now_us || !raw->sleep_ms || !raw->dma_buf_size || !raw->dma_write ||
      !raw->ddma_arm_start || !raw->ddma_finish || !raw->dma_read || !raw->dma_isa_offset || !raw->ddma_arm_read) {
    snprintf(err, errlen, "this it8888vdma driver cannot do floppy DMA");
    return -1;
  }
  size = raw->dma_buf_size(raw->ctx);
  if (size < ISA8888_DMA_MAX || raw->dma_isa_offset(raw->ctx, ISA8888_DMA_MAX) != 0) {
    snprintf(err, errlen, "the driver's DMA buffer is not 64 KB on a 64 KB boundary: no room for both cards");
    return -1;
  }
  s = (isa8888_share *)calloc(1, sizeof(*s));
  if (!s) {
    snprintf(err, errlen, "out of memory");
    return -1;
  }
  s->raw = *raw;
  s->o = *o;
  if (!s->o.pace_us)
    s->o.pace_us = 20;
  s->card_buf = ISA8888_DMA_MAX - ISA8888_SHARE_FDC_BUF;

  memset(card, 0, sizeof(*card));
  card->ctx = s;
  card->port_read = c_rd;
  card->port_write = c_wr;
  card->port_read16 = raw->port_read16 ? c_rd16 : NULL;
  card->port_write16 = raw->port_write16 ? c_wr16 : NULL;
  card->port_write32 = raw->port_write32 ? c_wr32 : NULL;
  card->port_batch = raw->port_batch ? c_batch : NULL;
  card->dma_buf_size = c_size;
  card->dma_write = c_dw;
  card->ddma_arm_start = c_arm; /* no ring: it would keep the turn for good */
  card->arm_ready = c_ready;
  card->ddma_finish = c_fin;
  card->finish_info = raw->finish_info ? c_fin_info : NULL;
  card->now_us = b_now;
  card->sleep_ms = b_sleep;
  card->spin_us = raw->spin_us ? b_spin : NULL;
  card->stop_all = b_stop;
  card->was_slow = s->raw.was_slow ? b_was_slow : NULL;

  memset(fdc, 0, sizeof(*fdc));
  fdc->ctx = s;
  fdc->port_read = f_rd;
  fdc->port_write = f_wr;
  fdc->dma_buf_size = f_size;
  fdc->dma_write = f_dw;
  fdc->dma_read = f_dr;
  fdc->dma_isa_offset = f_off;
  fdc->ddma_arm_read = f_arm_rd;
  fdc->ddma_arm_write = raw->ddma_arm_write ? f_arm_wr : NULL;
  fdc->ddma_finish = f_fin;
  fdc->now_us = f_now;
  fdc->sleep_ms = f_sleep;
  fdc->stop_all = b_stop;
  fdc->was_slow = s->raw.was_slow ? b_was_slow : NULL;
  *out = s;
  return 0;
}

void isa8888_share_net(isa8888_share *s, isa8888_backend *net)
{
  memset(net, 0, sizeof(*net));
  net->ctx = s;
  net->port_read = n_rd;
  net->port_write = n_wr;
  net->port_read16 = s->raw.port_read16 ? n_rd16 : NULL;
  net->port_write16 = s->raw.port_write16 ? n_wr16 : NULL;
  net->mem_read = s->raw.mem_read ? n_mrd : NULL;
  net->mem_write = s->raw.mem_write ? n_mwr : NULL;
  net->now_us = n_now;
  net->sleep_ms = b_sleep;
  net->spin_us = s->raw.spin_us ? b_spin : NULL;
  net->stop_all = b_stop;
  net->was_slow = s->raw.was_slow ? b_was_slow : NULL;
  net->busy = n_busy;
}

void isa8888_share_gfx(isa8888_share *s, isa8888_backend *gfx)
{
  memset(gfx, 0, sizeof(*gfx));
  gfx->ctx = s;
  gfx->port_read = g_rd;
  gfx->port_write = g_wr;
  gfx->port_write16 = s->raw.port_write16 ? g_wr16 : NULL;
  gfx->port_write32 = s->raw.port_write32 ? g_wr32 : NULL;
  gfx->port_batch = s->raw.port_batch ? g_batch : NULL;
  gfx->now_us = g_now;
  gfx->sleep_ms = b_sleep;
  gfx->spin_us = s->raw.spin_us ? b_spin : NULL;
  gfx->stop_all = b_stop;
  gfx->was_slow = s->raw.was_slow ? b_was_slow : NULL;
}

void isa8888_share_close(isa8888_share *s) { free(s); }

void isa8888_share_get_stats(isa8888_share *s, isa8888_share_stats *st)
{
  lk(s);
  *st = s->st;
  ul(s);
}
