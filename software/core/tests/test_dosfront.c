/* SPDX-License-Identifier: MIT */
/* isa8888_dosfront with a small simulated GF1: a game that uploads by DMA and
   takes the card's interrupts, through caught port accesses only. */
#include "../cards/isa8888_dosfront.h"
#include "../cards/isa8888_pgus.h"
#include "pgus_card.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK(c, ...) do { ++g_checks; if (!(c)) { ++g_failed; printf("  FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define ALIAS 0x8000u

/* ---- the card ---- */
typedef struct card {
  uint64_t now;
  uint8_t buf[65536], dram[0x100000];
  uint8_t reg, voice, ctl45, irq; /* irq: 2x6 */
  uint16_t r42, r43, r44, lo;
  uint8_t v00[32];
  int armed, run;
  uint32_t count;
  uint64_t done_at, timer_at;
  unsigned arms, finishes, words, bad_kick, outside, multi_arm;
} card;

static void card_time(card *c)
{
  if (c->run && c->now >= c->done_at) { c->run = 2; }
  if ((c->ctl45 & 0x04) && c->timer_at && c->now >= c->timer_at) { c->irq |= 0x04; c->timer_at += 5000; }
}
static int c_rd(void *x, uint16_t port, uint8_t *v)
{
  card *c = (card *)x;
  unsigned p = (unsigned)port - ALIAS;
  c->now += 2;
  card_time(c);
  *v = 0;
  if (p < 0x240 || p > 0x347 || (p > 0x24F && p < 0x340)) { ++c->outside; return 0; }
  if (p == 0x246) *v = c->irq;
  else if (p == 0x345 && c->reg == 0x41) { *v = (uint8_t)(c->run == 2 ? 0x40 : 0); if (c->run == 2) c->run = 0; }
  else if (p == 0x347) *v = c->dram[((uint32_t)(c->r44 >> 8) << 16 | c->r43) & 0xFFFFF];
  return 0;
}
static int c_wr(void *x, uint16_t port, uint8_t v)
{
  card *c = (card *)x;
  unsigned p = (unsigned)port - ALIAS;
  c->now += 2;
  card_time(c);
  if (p < 0x240 || p > 0x347 || (p > 0x24F && p < 0x340)) { ++c->outside; return 0; }
  if (p == 0x342) c->voice = v & 31;
  else if (p == 0x343) c->reg = v;
  else if (p == 0x344) c->lo = v;
  else if (p == 0x347) c->dram[((uint32_t)(c->r44 >> 8) << 16 | c->r43) & 0xFFFFF] = v;
  else if (p == 0x345) {
    uint16_t w = (uint16_t)((uint16_t)v << 8 | c->lo);
    if (c->reg == 0x42) c->r42 = w;
    if (c->reg == 0x43) c->r43 = w;
    if (c->reg == 0x44) c->r44 = w;
    if (c->reg == 0x00) c->v00[c->voice] = v;
    if (c->reg == 0x45) { c->ctl45 = v; c->irq &= (uint8_t)~0x04; if ((v & 4) && !c->timer_at) c->timer_at = c->now + 5000; }
    if (c->reg == 0x41 && (v & 1)) {
      uint32_t i, a = (uint32_t)c->r42 << 4;
      if (!c->armed) { ++c->bad_kick; return 0; }
      for (i = 0; i < c->count; ++i) c->dram[(a + i) & 0xFFFFF] = c->buf[i];
      c->run = 1;
      c->done_at = c->now + (uint64_t)c->count * 1000000u / 115000u;
    }
  }
  return 0;
}
static int c_wr16(void *x, uint16_t port, uint16_t v) { ++((card *)x)->words; c_wr(x, port, (uint8_t)v); return c_wr(x, (uint16_t)(port + 1), (uint8_t)(v >> 8)); }
static uint32_t c_size(void *x) { (void)x; return 65536; }
static int c_dmaw(void *x, uint32_t off, const uint8_t *d, uint32_t n) { memcpy(((card *)x)->buf + off, d, n); return 0; }
static int c_arm(void *x, unsigned ch, uint32_t n, uint64_t dl) { card *c = (card *)x; (void)ch; (void)dl; c->multi_arm += (unsigned)c->armed; c->armed = 1; c->count = n; ++c->arms; return 0; }
static int c_fin(void *x, int *gone) { card *c = (card *)x; c->armed = 0; ++c->finishes; *gone = 0; return 0; }
static uint64_t c_now(void *x) { return ((card *)x)->now; }
static void c_sleep(void *x, uint32_t ms) { ((card *)x)->now += (uint64_t)ms * 1000u; card_time((card *)x); }

/* ---- the PC and the game ---- */
typedef struct pc {
  card c;
  isa8888_dosfront *f;
  uint8_t ram[1 << 20];
  int open;                    /* interrupts can be taken */
  unsigned handler, timer_irqs, dma_irqs, nested;
  int handler_acks;            /* 0 = a handler that ignores its card */
  int in_handler;
  int tick_in_handler;
  uint8_t real[256];           /* writes the PC's own 8237 got */
  unsigned real_unmasked;      /* ... that would unmask channel 1 */
  int real_ff;
  void (*fn)(void *);
  void *arg;
  uint64_t job_t;
  unsigned jobs;
} pc;

static int e_open(void *x, unsigned irq) { CHECK(irq == 5, "irq %u", irq); return ((pc *)x)->open; }
static void e_call(void *x, unsigned irq)
{
  pc *p = (pc *)x;
  uint8_t s;
  (void)irq;
  p->nested += (unsigned)p->in_handler;
  p->in_handler = 1;
  ++p->handler;
  if (p->tick_in_handler)
    isa8888_dosfront_tick(p->f);
  if (p->handler_acks) {
    s = (uint8_t)isa8888_dosfront_in(p->f, 0x246, 1);
    if (s & 0x04) {
      ++p->timer_irqs;
      isa8888_dosfront_out(p->f, 0x343, 1, 0x45);
      isa8888_dosfront_out(p->f, 0x345, 1, 0x00);
      isa8888_dosfront_out(p->f, 0x345, 1, 0x04);
    }
    if (s & 0x80) {
      isa8888_dosfront_out(p->f, 0x343, 1, 0x41);
      if (isa8888_dosfront_in(p->f, 0x345, 1) & 0x40)
        ++p->dma_irqs;
    }
  }
  p->in_handler = 0;
}
static void e_mem(void *x, uint32_t phys, uint8_t *d, uint32_t n) { memcpy(d, ((pc *)x)->ram + phys, n); }
static uint8_t e_in(void *x, uint16_t port) { pc *p = (pc *)x; if (port < 8) p->real_ff ^= 1; return port == 8 ? 0x44 : (uint8_t)(0xA0 + port); }
static void e_out(void *x, uint16_t port, uint8_t v)
{
  pc *p = (pc *)x;
  if (port < 8) p->real_ff ^= 1;
  if (port == 0x0C || port == 0x0D) p->real_ff = 0;
  if (port == 0x0E || (port == 0x0F && !(v & 2)) || (port == 0x0A && v == 1)) ++p->real_unmasked;
  p->real[port] = v;
}
static int e_job(void *x, void (*fn)(void *), void *arg) { pc *p = (pc *)x; p->fn = fn; p->arg = arg; p->job_t = p->c.now; ++p->jobs; return 0; }
/* the job runs in one go once 2 ms have passed, or when somebody waits for it */
static int e_done(void *x, int wait) { pc *p = (pc *)x; if (p->fn && (wait || p->c.now - p->job_t >= 2000)) { p->fn(p->arg); p->fn = NULL; } return p->fn == NULL; }

static uint32_t make_pio_max;
static pc *make(int background, int pc_chip)
{
  pc *p = (pc *)calloc(1, sizeof(*p));
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_dosfront_env e;
  p->c.now = 1000000;
  p->open = p->handler_acks = 1;
  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.gus_upload_ddma = 1;
  cfg.gus_async = background;
  cfg.gus_pio_max = make_pio_max;
  cfg.status_poll_ticks = 1;
  CHECK(cfg.base == 0x240 && cfg.irq == 5 && cfg.dma == 1, "defaults %X %d %d", cfg.base, cfg.irq, cfg.dma);
  isa8888_config_parse_ports(&cfg, "240-24f,340-347", ALIAS);
  memset(&be, 0, sizeof(be));
  be.ctx = &p->c;
  be.port_read = c_rd;
  be.port_write = c_wr;
  be.port_write16 = c_wr16;
  be.dma_buf_size = c_size;
  be.dma_write = c_dmaw;
  be.ddma_arm_start = c_arm;
  be.ddma_finish = c_fin;
  be.now_us = c_now;
  be.sleep_ms = c_sleep;
  memset(&e, 0, sizeof(e));
  e.ctx = p;
  e.irq_open = e_open;
  e.irq_call = e_call;
  e.mem_read = e_mem;
  if (pc_chip) { e.port_in = e_in; e.port_out = e_out; }
  if (background) { e.job_start = e_job; e.job_done = e_done; }
  p->f = isa8888_dosfront_create(&cfg, &be, &e);
  CHECK(p->f != NULL, "create");
  return p;
}
static void end(pc *p)
{
  isa8888_dosfront_stats st;
  isa8888_dosfront_get_stats(p->f, &st);
  CHECK(st.reentered == 0 && p->nested == 0, "reentered %u, nested %u", (unsigned)st.reentered, p->nested);
  CHECK(p->real_unmasked == 0, "channel 1 unmasked on the PC's own chip");
  isa8888_dosfront_destroy(p->f);
  CHECK(!p->c.armed && !p->c.bad_kick && !p->c.outside && !p->c.multi_arm, "card rules: armed %d kick %u outside %u arms %u",
        p->c.armed, p->c.bad_kick, p->c.outside, p->c.multi_arm);
  free(p);
}
static void out(pc *p, uint16_t port, uint8_t v) { isa8888_dosfront_out(p->f, port, 1, v); }
static uint8_t in(pc *p, uint16_t port) { return (uint8_t)isa8888_dosfront_in(p->f, port, 1); }
static void ms(pc *p, unsigned n) { while (n--) { p->c.now += 1000; card_time(&p->c); isa8888_dosfront_tick(p->f); } }

/* as a GUS driver does it */
static void setup8237(pc *p, uint32_t phys, uint32_t n)
{
  out(p, 0x0A, 5);
  out(p, 0x0C, 0);
  out(p, 0x0B, 0x49);
  out(p, 0x02, (uint8_t)phys);
  out(p, 0x02, (uint8_t)(phys >> 8));
  out(p, 0x83, (uint8_t)(phys >> 16));
  out(p, 0x03, (uint8_t)(n - 1));
  out(p, 0x03, (uint8_t)((n - 1) >> 8));
  out(p, 0x0A, 1);
}
static void kick(pc *p, uint32_t dram, uint8_t ctl)
{
  out(p, 0x343, 0x42);
  isa8888_dosfront_out(p->f, 0x344, 2, dram >> 4);
  out(p, 0x343, 0x41);
  out(p, 0x345, ctl);
}

static void test_upload(int background, int pc_chip)
{
  pc *p = make(background, pc_chip);
  unsigned i, k;
  printf("uploads, %s, %s\n", background ? "background" : "blocking", pc_chip ? "with the PC's 8237" : "shadow only");
  for (i = 0; i < 0x20000; ++i)
    p->ram[0x30000 + i] = (uint8_t)(i * 7 + (i >> 8));
  for (k = 0; k < 60; ++k) {
    uint32_t src = 0x30000 + k * 777u, dst = k * 1024u, n = 200u + k * 13u;
    if ((src & 0xFFFF) + n > 0x10000) continue;
    setup8237(p, src, n);
    kick(p, dst, 0x21);
    ms(p, 20);
    CHECK(p->dma_irqs == k + 1, "upload %u: %u interrupts", k, p->dma_irqs);
    CHECK(!memcmp(p->c.dram + dst, p->ram + src, n), "upload %u: data", k);
    CHECK((in(p, 0x08) & 0x02) != 0, "upload %u: 8237 terminal count", k);
    CHECK((in(p, 0x08) & 0x02) == 0, "upload %u: cleared by the read", k);
    out(p, 0x0C, 0);
    CHECK(in(p, 0x03) == 0xFF && in(p, 0x03) == 0xFF, "upload %u: count FFFF at the end", k);
    p->dma_irqs = k + 1;
  }
  CHECK(p->c.arms == 60 && p->c.finishes >= 60, "%u arms", p->c.arms);
  CHECK(!background || p->jobs == 60 - 32, "%u in the background", p->jobs);
  /* kick first, unmask after */
  setup8237(p, 0x31000, 256);
  out(p, 0x0A, 5);
  kick(p, 0x40000, 0x01);
  CHECK(p->c.arms == 60, "a masked channel holds the upload");
  out(p, 0x0A, 1);
  ms(p, 20);
  CHECK(p->c.arms == 61 && !memcmp(p->c.dram + 0x40000, p->ram + 0x31000, 256), "it runs at the unmask");
  out(p, 0x343, 0x41);
  CHECK(in(p, 0x345) & 0x40, "polled terminal count");
  CHECK(!(in(p, 0x345) & 0x40), "once");
  end(p);
}

/* gus_pio_max: small uploads by the CPU between DMA ones, to the same DRAM */
static void test_small(int background)
{
  pc *p;
  unsigned i, k, bad = 0, small = 0;
  static uint8_t want[0x2000];
  printf("small uploads without DMA, %s\n", background ? "background" : "blocking");
  make_pio_max = 256;
  p = make(background, 1);
  make_pio_max = 0;
  memset(want, 0, sizeof want);
  for (k = 0; k < 400; ++k) {
    static const uint16_t sizes[] = { 32, 256, 257, 96, 1024, 1, 512, 192 };
    uint32_t n = sizes[k & 7u], dst = (k * 5u % 16u) * 0x100u, src = 0x30000u + (k % 7u) * 0x800u;
    uint8_t ctl = (k % 3u) || n > 256 ? 0x21 : 0xA1; /* the simulated DMA does not invert */
    unsigned irqs = p->dma_irqs;
    uint64_t t = p->c.now;
    for (i = 0; i < n; ++i) {
      p->ram[src + i] = (uint8_t)(k % 5u ? i * k : 0x80);  /* silence too: often there already */
      want[dst + i] = (uint8_t)(p->ram[src + i] ^ (ctl & 0x80));
    }
    setup8237(p, src, n);
    kick(p, dst, ctl);
    if (n <= 256) {
      ++small;
      CHECK(p->c.now - t < 2000, "upload %u: %u bytes took %u us", k, (unsigned)n, (unsigned)(p->c.now - t));
    }
    ms(p, 14);
    CHECK(p->dma_irqs == irqs + 1, "upload %u: one interrupt, %u", k, p->dma_irqs - irqs);
    CHECK((in(p, 0x08) & 0x02) != 0, "upload %u: 8237 terminal count", k);
    bad += memcmp(p->c.dram, want, sizeof want) != 0;
  }
  CHECK(bad == 0, "card memory different after %u of 400 uploads", bad);
  CHECK(p->c.arms == 400 - small, "%u DMA uploads, %u small ones", p->c.arms, small);
  end(p);
}

static void test_irq(void)
{
  pc *p = make(0, 1);
  unsigned n;
  isa8888_dosfront_stats st;
  printf("interrupts\n");
  out(p, 0x240, 0x0B);
  out(p, 0x343, 0x45);
  out(p, 0x345, 0x04);
  ms(p, 200);
  CHECK(p->timer_irqs >= 38 && p->timer_irqs <= 41, "a 5 ms timer: %u in 200 ms", p->timer_irqs);
  CHECK(p->handler == p->timer_irqs, "%u calls", p->handler);
  p->open = 0;
  n = p->handler;
  ms(p, 50);
  CHECK(p->handler == n, "masked: none given");
  p->open = 1;
  ms(p, 1);
  CHECK(p->handler == n + 1, "the one that waited comes at once (%u)", p->handler - n);
  p->tick_in_handler = 1;
  ms(p, 50);
  CHECK(p->nested == 0, "a tick inside the handler does not call it again");
  p->tick_in_handler = 0;
  p->handler_acks = 0;
  n = p->handler;
  ms(p, 50);
  CHECK(p->handler - n <= 50 * 4, "a handler that ignores its card: %u calls in 50 ms", p->handler - n);
  isa8888_dosfront_get_stats(p->f, &st);
  CHECK(st.irq_waits >= 45 && st.busy_ticks == 0, "waits %u, busy %u", (unsigned)st.irq_waits, (unsigned)st.busy_ticks);
  p->handler_acks = 1;
  end(p);
}

static void test_ports(void)
{
  pc *p = make(0, 1);
  unsigned port, n = 0;
  printf("ports\n");
  for (port = 0; port < 0x10000; ++port)
    n += (unsigned)isa8888_dosfront_owns(p->f, (uint16_t)port);
  CHECK(n == 16 + 4 + 16 + 8, "%u ports caught", n);
  CHECK(!isa8888_dosfront_owns(p->f, 0x20) && !isa8888_dosfront_owns(p->f, 0x80) && !isa8888_dosfront_owns(p->f, 0xC0), "not the PIC, 80h, C0h");
  /* other channels: the PC's chip answers and gets every write */
  out(p, 0x0C, 0);
  out(p, 0x04, 0x12);
  CHECK(p->real[4] == 0x12 && p->real_ff == 1, "channel 2 reaches the PC's chip");
  CHECK(in(p, 0x04) == 0xA4 && p->real_ff == 0, "and is read from it");
  out(p, 0x02, 0x34);
  out(p, 0x02, 0x56);
  CHECK(in(p, 0x02) == 0x34 && in(p, 0x02) == 0x56 && p->real_ff == 0, "channel 1 from the shadow, both flip-flops in step");
  out(p, 0x0E, 0);
  CHECK(p->real[0x0F] == 0x02, "clear all masks keeps channel 1 masked there (%02X)", p->real[0x0F]);
  out(p, 0x0F, 0);
  CHECK(p->real[0x0F] == 0x02, "so does a mask write");
  out(p, 0x0A, 1);
  CHECK(p->real[0x0A] == 5, "and a single unmask");
  p->real[0x09] = 0;
  out(p, 0x09, 0x05);
  CHECK(p->real[0x09] == 0, "no software request on channel 1");
  CHECK(in(p, 0x08) == 0x44, "status of the other channels from the PC (%02X)", in(p, 0x08));
  out(p, 0x83, 0x07);
  out(p, 0x0D, 0);
  CHECK(in(p, 0x83) == 0x07 && in(p, 0x0F) == 0x0F, "a master clear masks all and keeps the page");
  /* DRAM poke and peek with word register writes */
  out(p, 0x343, 0x44);
  isa8888_dosfront_out(p->f, 0x344, 2, 0x0300);
  out(p, 0x343, 0x43);
  isa8888_dosfront_out(p->f, 0x344, 2, 0x1234);
  out(p, 0x347, 0x99);
  CHECK(p->c.dram[0x31234] == 0x99 && in(p, 0x347) == 0x99, "DRAM poke");
  CHECK(isa8888_dosfront_in(p->f, 0x300, 1) == 0xFF, "a port that is not ours reads FFh");
  end(p);
}

/* ---- a PicoGUS without its GUS: ports only, and the MIDI port's own interrupt ---- */
typedef struct pg {
  pgus_card c;
  uint64_t us;
  isa8888_dosfront *f;
  int open, irqs, over, ack, ev, other;
  unsigned wrong;
} pg;
static int pg_rd(void *x, uint16_t p, uint8_t *v) { pg *g = (pg *)x; g->us += 2; *v = 0xFF; (void)pc_rd(&g->c, p & 0x3FFu, v, g->us); return 0; }
static int pg_wr(void *x, uint16_t p, uint8_t v) { pg *g = (pg *)x; g->us += 2; if (!pc_wr(&g->c, p & 0x3FFu, v, g->us)) ++g->wrong; return 0; }
static uint64_t pg_us(void *x) { return ((pg *)x)->us += 1; }
static void pg_sleep(void *x, uint32_t ms) { ((pg *)x)->us += (uint64_t)ms * 1000u; }
static int pg_open(void *x, unsigned irq) { CHECK(irq == 9, "irq %u", irq); return ((pg *)x)->open; }
static const uint8_t pg_tune[][4] = {   /* a chord on, then off */
  {1, 0x90, 60, 100}, {0, 0x90, 64, 100}, {0, 0x90, 67, 100}, {20, 0x90, 60, 0}, {0, 0x90, 64, 0}, {0, 0x90, 67, 0}, {2, 0xFC, 0, 0}
};
static void pg_call(void *x, unsigned irq)      /* the game's handler */
{
  pg *g = (pg *)x;
  uint8_t v;
  int i;
  (void)irq;
  ++g->irqs;
  if (isa8888_dosfront_in(g->f, 0x331, 1) & 0x80) return;
  v = (uint8_t)isa8888_dosfront_in(g->f, 0x330, 1);
  if (v == 0xFE) g->ack = 1;
  else if (v == 0xFC) g->over = 1;
  else if (v == 0xF0 && g->ev < 7) { for (i = 0; i < (g->ev == 6 ? 2 : 4); ++i) isa8888_dosfront_out(g->f, 0x330, 1, pg_tune[g->ev][i]); ++g->ev; }
  else ++g->other;
}
static void pg_mem(void *x, uint32_t phys, uint8_t *d, uint32_t n) { (void)x; (void)phys; memset(d, 0, n); }
static void pg_ms(pg *g, int n) { while (n--) { g->us += 1000; isa8888_dosfront_tick(g->f); } }
static void pg_cmd(pg *g, uint8_t v)
{
  g->ack = 0;
  isa8888_dosfront_out(g->f, 0x331, 1, v);
  pg_ms(g, 20);
  CHECK(g->ack, "command %02X has its interrupt", v);
}
static void test_pgus(void)
{
  static pg g;
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_dosfront_env e;
  isa8888_dosfront_stats st;
  int i, n[4] = {0, 0, 0, 0};
  uint64_t t0;
  memset(&be, 0, sizeof be);
  memset(&e, 0, sizeof e);
  g.us = 1000000;
  g.c.has = 0x1F; g.c.mpu = 0x330; g.c.tandy = 0x2C0; g.c.cms = 0x220; g.c.opl = 0x388; g.c.joy = g.c.pad = 1;
  be.ctx = e.ctx = &g;
  be.port_read = pg_rd; be.port_write = pg_wr; be.now_us = pg_us; be.sleep_ms = pg_sleep;
  e.irq_open = pg_open; e.irq_call = pg_call; e.mem_read = pg_mem; e.guest_us = pg_us;
  isa8888_config_defaults(&cfg, ISA8888_CARD_GENERIC);
  cfg.irq = cfg.midi_irq = 9;
  CHECK(!isa8888_dosfront_create(&cfg, &be, &e), "one IRQ for both is refused");
  cfg.irq = -1;
  isa8888_config_parse_ports(&cfg, "330-331,201,c0-c7:82c0,2c0-2c7:82c0,220-22f,388-38b:8788", ALIAS);
  g.f = isa8888_dosfront_create(&cfg, &be, &e);
  CHECK(g.f != NULL, "create");
  CHECK(isa8888_dosfront_owns(g.f, 0xC0) && isa8888_dosfront_owns(g.f, 0x389) && !isa8888_dosfront_owns(g.f, 0x02) && !isa8888_dosfront_owns(g.f, 0x83),
        "its ports, and not the DMA chip's");
  isa8888_dosfront_out(g.f, 0xC0, 1, 0x8C);
  isa8888_dosfront_out(g.f, 0x2C0, 1, 0x1A);
  CHECK(g.c.psg_n == 2 && g.c.psg[0] == 0x8C && g.c.psg[1] == 0x1A, "Tandy at C0h and 2C0h");
  isa8888_dosfront_out(g.f, 0x221, 1, 0x14);
  isa8888_dosfront_out(g.f, 0x220, 1, 0x01);
  CHECK(g.c.saa[0][0x14] == 1, "CMS");
  isa8888_dosfront_out(g.f, 0x388, 1, 0xA0);
  isa8888_dosfront_out(g.f, 0x389, 1, 0x57);
  CHECK(g.c.opl_r[0xA0] == 0x57, "AdLib");

  /* a game counts how long each axis stays high */
  isa8888_dosfront_out(g.f, 0x201, 1, 0);
  t0 = g.us;
  while (g.us - t0 < 3000) { uint8_t v = (uint8_t)isa8888_dosfront_in(g.f, 0x201, 1); for (i = 0; i < 4; ++i) n[i] += v >> i & 1; g.us += 10; }
  CHECK(n[0] > 35 && n[0] < 60 && n[3] == n[0], "the sticks: %d %d", n[0], n[3]);

  /* MIDI: with the interrupt shut nothing is lost and nothing is called */
  isa8888_dosfront_out(g.f, 0x331, 1, 0xFF);
  pg_ms(&g, 30);
  CHECK(g.irqs == 0, "shut");
  g.open = 1;
  pg_ms(&g, 3);
  CHECK(g.irqs == 1 && g.ack, "then it comes, once (%d)", g.irqs);
  pg_ms(&g, 50);
  CHECK(g.irqs == 1, "and not again");
  pg_cmd(&g, 0xEC);
  isa8888_dosfront_out(g.f, 0x330, 1, 1);
  pg_cmd(&g, 0xB8);
  pg_cmd(&g, 0x0A);
  for (i = 0; i < 400 && !g.over; ++i) pg_ms(&g, 1);
  CHECK(g.over && g.ev == 7 && !g.other, "the tune: over %d, %d events, %d other bytes", g.over, g.ev, g.other);
  CHECK(g.c.midi_n == 18 && g.c.midi[7] == 67 && g.c.midi[17] == 0, "%d MIDI bytes", g.c.midi_n);
  CHECK(i > 80 && i < 150, "in %d ms", i);
  isa8888_dosfront_get_stats(g.f, &st);
  CHECK(st.midi_irqs == (uint32_t)g.irqs && st.irqs == 0 && !st.reentered && !g.wrong, "counts: %u %u %u %u",
        (unsigned)st.midi_irqs, (unsigned)st.irqs, (unsigned)st.reentered, g.wrong);
  /* UART mode: bytes straight through, no interrupt */
  pg_cmd(&g, 0x3F);
  i = g.irqs;
  g.c.midi_n = 0;
  isa8888_dosfront_out(g.f, 0x330, 1, 0x90);
  isa8888_dosfront_out(g.f, 0x330, 1, 60);
  pg_ms(&g, 5);
  CHECK(g.c.midi_n == 2 && g.irqs == i, "UART");
  isa8888_dosfront_destroy(g.f);
}

int main(void)
{
  test_pgus();
  test_ports();
  test_small(0);
  test_small(1);
  test_irq();
  test_upload(0, 0);
  test_upload(0, 1);
  test_upload(1, 1);
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
