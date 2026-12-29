/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_share: the bridge core in GUS mode and the
   floppy reader on one simulated ISA8888 (isa8888_fdc_sim with gus_base), each
   from its own thread, with uploads on a third (gus_async).  The simulated
   bridge checks the rules: one channel armed at a time, a read as the last
   access before an arm and a finish, nothing between an arm and its FDC
   command, nothing after a stop. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../cards/isa8888_share.h"
#include "../cards/isa8888_floppy.h"
#include "../backends/sim/isa8888_fdc_sim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SECT 720u
static uint8_t disk[SECT * 512u];
static int verbose;

/* the raw backend: the simulated one, with what only the driver has added */
static isa8888_backend sim;
static uint64_t last_end, min_gap;   /* PicoGUS accesses while the floppy's DMA runs */
static int fdc_armed;
static unsigned batches, wide;
static void note(uint16_t p)
{
  uint64_t t = sim.now_us(sim.ctx);
  if (fdc_armed && p < 0x8700u && last_end && t - last_end < min_gap)
    min_gap = t - last_end;
}
/* a third card at 8300h: 32 bytes of memory, never touched while the card's DMA runs */
static uint8_t nic[32];
static int nic_wrote;               /* the last access was a write to it */
static int card_armed;
static unsigned nic_n, nic_bad;
static int raw_real;
static int is_nic(uint16_t p) { return p >= 0x8300u && p < 0x8320u; }
static void nic_note(void)
{
  ++nic_n;
  if (__atomic_load_n(&card_armed, __ATOMIC_SEQ_CST)) ++nic_bad;
}
/* a PicoGFX at 86A0h, on a thread of its own: what arrives, in order */
static uint32_t gfx_sum, gfx_words;
static unsigned gfx_bad, gfx_big, gfx_wrote_big, gfx_slow;
static int is_gfx(uint16_t p) { return p >= 0x86A0u && p < 0x86B0u; }
static void gfx_note(uint32_t v)
{
  uint64_t t = sim.now_us(sim.ctx);
  if (__atomic_load_n(&card_armed, __ATOMIC_SEQ_CST)) ++gfx_bad;
  gfx_sum = gfx_sum * 31u + v;
  __atomic_add_fetch(&gfx_words, 1, __ATOMIC_SEQ_CST);
  while (raw_real && sim.now_us(sim.ctx) - t < (gfx_slow ? gfx_slow : 5u)) { } /* its time on the bus */
}
static int r_wr32(void *c, uint16_t p, uint32_t v)
{
  if (!is_gfx(p)) return -1;
  note(p);
  nic_wrote = 1;
  gfx_note(v);
  last_end = sim.now_us(c);
  return 0;
}
static int r_rd(void *c, uint16_t p, uint8_t *v)
{
  int rc;
  note(p);
  if (is_gfx(p)) {
    if (__atomic_load_n(&card_armed, __ATOMIC_SEQ_CST)) ++gfx_bad;
    nic_wrote = 0; sim.port_read(c, p, v); *v = 0x21; /* the simulated bridge sees a read */
    last_end = sim.now_us(c); return 0;
  }
  nic_wrote = 0;
  if (is_nic(p)) { nic_note(); *v = nic[p & 31]; last_end = sim.now_us(c); return 0; }
  rc = sim.port_read(c, p, v);
  last_end = sim.now_us(c);
  return rc;
}
static int r_wr(void *c, uint16_t p, uint8_t v)
{
  int rc;
  note(p);
  nic_wrote = is_nic(p);
  if (is_nic(p)) { nic_note(); nic[p & 31] = v; last_end = sim.now_us(c); return 0; }
  rc = sim.port_write(c, p, v);
  last_end = sim.now_us(c);
  return rc;
}
static uint8_t card_mem[1024]; /* its memory, at D0000h */
static unsigned big_during_fdc, wr_before_arm;
static int r_mrd(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  (void)w;
  nic_note();
  nic_wrote = 0;
  if (fdc_armed && n > 16u) ++big_during_fdc;
  memcpy(d, card_mem + (a - 0xD0000u), n);
  last_end = sim.now_us(c);
  return 0;
}
static int r_mwr(void *c, uint32_t a, unsigned w, const uint8_t *d, uint32_t n)
{
  (void)w;
  nic_note();
  nic_wrote = 1;
  if (fdc_armed && n > 16u) ++big_during_fdc;
  memcpy(card_mem + (a - 0xD0000u), d, n);
  last_end = sim.now_us(c);
  return 0;
}
static int r_wr16(void *c, uint16_t p, uint16_t v)
{
  ++wide;
  return r_wr(c, p, (uint8_t)v) || sim.port_write(c, (uint16_t)(p + 1), (uint8_t)(v >> 8));
}
static int r_batch(void *c, const isa8888_port_op *o, unsigned n)
{
  ++batches;
  if (n && is_gfx(o->port)) {
    if (n > gfx_big) gfx_big = n;
    if (fdc_armed && n > 1u) ++gfx_wrote_big;
    while (n--) {
      if (r_wr32(c, o->port, o->value)) return -1;
      ++o;
    }
    return 0;
  }
  while (n--) {
    if (r_wr(c, o->port, (uint8_t)o->value)) return -1;
    ++o;
  }
  return 0;
}
static int r_arm(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl)
{
  int rc = sim.ddma_arm_read(c, ch, off, n, dl);
  wr_before_arm += (unsigned)nic_wrote;
  CHECK(off >= ISA8888_DMA_MAX - ISA8888_SHARE_FDC_BUF);
  fdc_armed = rc == 0;
  return rc;
}
static int r_arm_start(void *c, unsigned ch, uint32_t n, uint64_t dl)
{
  int rc = sim.ddma_arm_start(c, ch, n, dl);
  wr_before_arm += (unsigned)nic_wrote;
  if (rc == 0) __atomic_store_n(&card_armed, 1, __ATOMIC_SEQ_CST);
  return rc;
}
static int fin_dead;
static int r_fin(void *c, int *gone)
{
  int rc = sim.ddma_finish(c, gone);
  fdc_armed = 0;
  __atomic_store_n(&card_armed, 0, __ATOMIC_SEQ_CST);
  if (fin_dead) { *gone = 1; return -1; }
  return rc;
}
static void r_spin(void *c, uint32_t us)
{
  uint64_t t = sim.now_us(c);
  while (sim.now_us(c) - t < us) { }
}
static uint32_t odd_off(void *c, uint32_t n) { (void)c; return n > 0x8000u ? 0xFFFFFFFFu : 0u; }

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static void lock_(void *c) { pthread_mutex_lock((pthread_mutex_t *)c); }
static void unlock_(void *c) { pthread_mutex_unlock((pthread_mutex_t *)c); }
static int mx_wanted;
static void lock_first(void *c)
{
  __atomic_add_fetch(&mx_wanted, 1, __ATOMIC_SEQ_CST);
  lock_(c);
  __atomic_sub_fetch(&mx_wanted, 1, __ATOMIC_SEQ_CST);
}
static void lock_low(void *c)
{
  unsigned i;
  for (i = 0; i < 100000u && __atomic_load_n(&mx_wanted, __ATOMIC_SEQ_CST); ++i) sched_yield();
  lock_(c);
}

static isa8888_backend raw, card, fdc, net, gfx;
static isa8888_share *sh;

static int open_all(int real_time, uint32_t slow_at)
{
  isa8888_fdc_sim_opts so;
  isa8888_share_opts o;
  char err[160] = "";
  memset(&so, 0, sizeof(so));
  so.data = disk; so.data_len = sizeof(disk); so.gus_base = 0x8240; so.real_time = real_time; so.slow_at = slow_at;
  if (isa8888_fdc_sim_open(&sim, &so, err, sizeof(err))) { printf("  sim: %s\n", err); ++fails; return -1; }
  raw = sim;
  raw.port_read = r_rd; raw.port_write = r_wr; raw.port_write16 = r_wr16; raw.port_batch = r_batch; raw.port_write32 = r_wr32;
  raw.mem_read = r_mrd; raw.mem_write = r_mwr;
  raw.ddma_arm_read = r_arm; raw.ddma_arm_start = r_arm_start; raw.ddma_finish = r_fin;
  raw.spin_us = real_time ? r_spin : NULL;
  last_end = 0; min_gap = 1000000; fdc_armed = 0; batches = wide = 0; fin_dead = 0;
  card_armed = 0; nic_n = nic_bad = 0; big_during_fdc = wr_before_arm = 0; nic_wrote = 0;
  memset(&o, 0, sizeof(o));
  o.fdc_base = 0x87F0; o.lock_ctx = &mx; o.lock = lock_first; o.unlock = unlock_; o.lock_low = lock_low;
  raw_real = real_time; gfx_sum = gfx_words = 0; gfx_bad = gfx_big = gfx_wrote_big = gfx_slow = 0;
  if (isa8888_share_open(&sh, &raw, &o, &card, &fdc, err, sizeof(err))) { printf("  share: %s\n", err); ++fails; return -1; }
  card.port_write32 = NULL; /* the simulated PicoGUS has none */
  isa8888_share_net(sh, &net);
  isa8888_share_gfx(sh, &gfx);
  return 0;
}
static void close_all(void) { isa8888_share_close(sh); isa8888_fdc_sim_close(&sim); }

static void logf_(void *c, const char *m) { (void)c; if (verbose) printf("    | %s\n", m); }
static isa8888_floppy *floppy_new(void)
{
  isa8888_floppy_opts fo;
  char err[160] = "";
  isa8888_floppy *f;
  memset(&fo, 0, sizeof(fo));
  fo.base = 0x87F0; fo.geometry = "360k"; fo.retries = 5; fo.motor_off_ms = 3000; fo.log = logf_;
  f = isa8888_floppy_create(&fdc, &fo, err, sizeof(err));
  if (!f) { printf("  floppy: %s\n", err); ++fails; }
  return f;
}

/* ---- the emulator around the bridge ---- */
static uint8_t ram[0x20000];
static isa8888_dma_state dma;
static int h_get(void *c, unsigned ch, isa8888_dma_state *st) { (void)c; (void)ch; *st = dma; return 0; }
static void h_set(void *c, unsigned ch, const isa8888_dma_state *st) { (void)c; (void)ch; dma = *st; }
static void h_mem(void *c, uint32_t a, uint8_t *d, uint32_t n) { (void)c; memcpy(d, ram + a, n); }
static void h_irq(void *c, unsigned i) { (void)c; (void)i; }
static void h_log(void *c, int l, const char *m) { (void)c; if (verbose || l == ISA8888_LOG_ERROR) printf("    > %s\n", m); }
static pthread_t jt;
static pthread_mutex_t jm = PTHREAD_MUTEX_INITIALIZER;
static int jrun, jended;
static void (*jfn)(void *);
static void *jarg;
static void *jmain(void *a)
{
  (void)a;
  jfn(jarg);
  pthread_mutex_lock(&jm); jended = 1; pthread_mutex_unlock(&jm);
  return NULL;
}
static int h_start(void *c, void (*fn)(void *), void *arg)
{
  (void)c;
  jfn = fn; jarg = arg; jended = 0;
  if (pthread_create(&jt, NULL, jmain, NULL)) return -1;
  jrun = 1;
  return 0;
}
static int h_done(void *c, int wait)
{
  int e;
  (void)c;
  if (!jrun) return 1;
  pthread_mutex_lock(&jm); e = jended; pthread_mutex_unlock(&jm);
  if (!e && !wait) return 0;
  pthread_join(jt, NULL);
  jrun = 0;
  return 1;
}

static volatile int fl_done;
static uint32_t fl_bad;
static uint32_t fl_sectors;
static void *floppy_main(void *a)
{
  isa8888_floppy *f = (isa8888_floppy *)a;
  uint8_t b[512];
  uint32_t i;
  for (i = 0; i < fl_sectors; ++i)
    if (isa8888_floppy_read(f, i, b) != ISA8888_FLOPPY_OK || memcmp(b, disk + i * 512u, 512))
      ++fl_bad;
  __atomic_store_n(&fl_done, 1, __ATOMIC_SEQ_CST);
  return NULL;
}

/* pictures without a pause, as isa8888_picogfx.cpp sends them */
static int gfx_stop;
static uint32_t gfx_sent_sum, gfx_sent, gfx_errs, gfx_late;
static void *gfx_main(void *a)
{
  isa8888_port_op o[160];
  uint32_t x = 1;
  unsigned i;
  (void)a;
  while (!__atomic_load_n(&gfx_stop, __ATOMIC_SEQ_CST)) {
    uint8_t v = 0;
    uint64_t t0 = gfx.now_us(gfx.ctx);
    for (i = 0; i < 160; ++i) {
      x = x * 1664525u + 1013904223u;
      o[i].port = 0x86AC; o[i].width = 4; o[i].reserved = 0; o[i].value = x;
      gfx_sent_sum = gfx_sent_sum * 31u + x;
    }
    if (gfx.port_read(gfx.ctx, 0x86A1, &v) || v != 0x21 || gfx.port_batch(gfx.ctx, o, 160)) { ++gfx_errs; break; }
    gfx_sent += 160;
    if (gfx.now_us(gfx.ctx) - t0 > 15000u) ++gfx_late;   /* its clock leaves the waiting out */
  }
  return NULL;
}

static void gf1(isa8888_bridge *br, uint8_t reg, uint16_t v)
{
  isa8888_io_write(br, 0x343, reg);
  isa8888_io_write(br, 0x344, (uint8_t)v);
  isa8888_io_write(br, 0x345, (uint8_t)(v >> 8));
}
static uint8_t peek(isa8888_bridge *br, uint32_t a)
{
  gf1(br, 0x43, (uint16_t)a);
  isa8888_io_write(br, 0x343, 0x44);
  isa8888_io_write(br, 0x345, (uint8_t)(a >> 16));
  return isa8888_io_read(br, 0x347);
}

static unsigned busy_long;

/* A game with 512-byte uploads and register traffic, while a disk is read. */
static void test_threads(int async)
{
  isa8888_config cfg;
  isa8888_host host;
  isa8888_bridge *br;
  isa8888_floppy *f;
  isa8888_fdc_sim_stats st;
  isa8888_share_stats ss;
  isa8888_stats bs;
  pthread_t ft, gt;
  unsigned ups = 0, i, bad = 0, busy = 0;
  if (open_all(1, 0)) return;
  f = floppy_new();
  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.dma = 1; cfg.gus_upload_ddma = 1; cfg.gus_async = async;
  CHECK(isa8888_config_parse_ports(&cfg, "240-24f,340-347", 0x8000) == 0);
  memset(&host, 0, sizeof(host));
  host.raise_irq = h_irq; host.lower_irq = h_irq; host.dma_get = h_get; host.dma_set = h_set;
  host.mem_read = h_mem; host.log = h_log; host.job_start = h_start; host.job_done = h_done;
  br = isa8888_create(&cfg, &card, &host);
  CHECK(br != NULL && f != NULL);
  if (!br || !f) return;
  fl_done = 0; fl_bad = 0; fl_sectors = async ? 54 : 18;
  gfx_stop = 0; gfx_sent = gfx_sent_sum = gfx_errs = gfx_late = 0;
  pthread_create(&gt, NULL, gfx_main, NULL);
  pthread_create(&ft, NULL, floppy_main, f);
  while (!__atomic_load_n(&fl_done, __ATOMIC_SEQ_CST)) {
    uint32_t a = (ups % 64u) * 512u;
    for (i = 0; i < 512; ++i) ram[0x1000 + i] = (uint8_t)(ups * 31u + i * 7u);
    isa8888_dma_mask_event(br, 1, 1);  /* the last upload ends here at the latest */
    memset(&dma, 0, sizeof(dma));
    dma.dir = 2;
    dma.base_addr = dma.cur_addr = 0x1000;
    dma.base_count = dma.cur_count = 511;
    gf1(br, 0x42, (uint16_t)(a >> 4));
    isa8888_io_write(br, 0x343, 0x41);
    isa8888_io_write(br, 0x345, 0x21);
    ++ups;
    for (i = 0; i < 8; ++i) {   /* the game goes on: voice registers and a status read */
      isa8888_io_write(br, 0x342, (uint8_t)i);
      gf1(br, 0x09, (uint16_t)(ups * 16u));
      isa8888_tick(br);
      /* the network card: its polls are left out during an upload, a program's accesses wait */
      if (net.busy(net.ctx)) ++busy;
      if (!net.busy(net.ctx) || i == 3) {
        uint8_t v = 0;
        uint64_t t0 = net.now_us(net.ctx);
        CHECK(net.port_write(net.ctx, (uint16_t)(0x8300 + i), (uint8_t)(ups + i)) == 0);
        CHECK(net.port_read(net.ctx, (uint16_t)(0x8300 + i), &v) == 0 && v == (uint8_t)(ups + i));
        if (i & 1) {
          uint8_t m[2], b[2];
          m[0] = (uint8_t)ups; m[1] = (uint8_t)(i * 7);
          CHECK(net.mem_write(net.ctx, 0xD0000u + (uint32_t)(i & 31) * 2u, 2, m, 2) == 0);
          CHECK(net.mem_read(net.ctx, 0xD0000u + (uint32_t)(i & 31) * 2u, 2, b, 2) == 0 && memcmp(m, b, 2) == 0);
        }
        if (net.now_us(net.ctx) - t0 > 3000u) ++busy_long;
        if (i == 5) {               /* a video card's: many bytes in one call */
          static uint8_t m[800], b[800];
          unsigned k;
          for (k = 0; k < sizeof(m); ++k) m[k] = (uint8_t)(ups + k * 3u);
          CHECK(net.mem_read(net.ctx, 0xD0040u, 4, b, sizeof(b)) == 0);
          CHECK(net.mem_write(net.ctx, 0xD0040u, 4, m, sizeof(m)) == 0);
          CHECK(memcmp(m, card_mem + 0x40, sizeof(m)) == 0);
        }
      }
      raw.sleep_ms(raw.ctx, 1);
    }
    isa8888_io_read(br, 0x246);
    for (i = 0; i < 512; i += 73)
      if (peek(br, a + i) != (uint8_t)(ups * 31u - 31u + i * 7u)) ++bad;
  }
  pthread_join(ft, NULL);
  isa8888_finish_upload(br);
  __atomic_store_n(&gfx_stop, 1, __ATOMIC_SEQ_CST);
  pthread_join(gt, NULL);
  isa8888_get_stats(br, &bs);
  CHECK(!isa8888_is_dead(br));
  isa8888_destroy(br);
  isa8888_floppy_destroy(f);
  isa8888_share_get_stats(sh, &ss);
  isa8888_fdc_sim_get_stats(&sim, &st);
  if (st.rule_breaks) printf("  rule break: %s\n", st.first_break);
  printf("  share, %s: %u uploads (%u waited for the floppy, longest %u ms), %u track reads, %u card accesses during them "
         "(%u paced, smallest gap %u us), %u floppy accesses waited, %u guard reads\n", async ? "uploads in the background" : "game waits",
         ups, ss.card_waits, ss.card_wait_max_ms, ss.fdc_turns, ss.card_during_fdc, ss.paced, (unsigned)min_gap, ss.fdc_waits, ss.guard_reads);
  printf("  third card: %u accesses (%u during floppy DMA, %u waited for an upload), %u polls left out, %u of them slow by its own clock\n",
         ss.net_accesses, ss.net_during_fdc, ss.net_waits, busy, busy_long);
  printf("  PicoGFX: %u writes in %u calls (%u during floppy DMA), %u waited for an upload (longest %u ms), %u let others go first, %u chunks slow by its own clock\n",
         gfx_sent, ss.gfx_calls, ss.gfx_during_fdc, ss.gfx_waits, ss.gfx_wait_max_ms, ss.gfx_yields, gfx_late);
  CHECK(gfx_errs == 0 && gfx_bad == 0 && gfx_words == gfx_sent && gfx_sum == gfx_sent_sum && gfx_sent > 1000u);
  CHECK(gfx_big == 8 && gfx_wrote_big == 0 && ss.gfx_during_fdc > 0 && ss.gfx_waits > 0 && ss.gfx_yields > 0);
  CHECK(nic_n == ss.net_accesses && nic_bad == 0 && ss.net_during_fdc > 0);
  CHECK(!async || (ss.net_waits > 0 && busy > 0));
  CHECK(big_during_fdc == 0 && wr_before_arm == 0);
  CHECK(busy_long * 20u <= ss.net_accesses);
  CHECK(fl_bad == 0 && bad == 0);
  CHECK(st.rule_breaks == 0 && st.accesses_after_stop == 0 && !st.stopped && !ss.stopped);
  CHECK(bs.ddma_arms == ups && bs.ddma_fallbacks == 0 && bs.ddma_timeouts == 0 && ss.card_turns == ups);
  CHECK(ups > 20 && ss.card_waits > 0 && ss.fdc_waits > 0 && ss.card_during_fdc > 0);
  CHECK(st.finishes == st.arms + st.gus_uploads);
  CHECK(min_gap >= 20);
  close_all();
}

static uint8_t pat(unsigned seq, uint32_t i) { return (uint8_t)(seq * 31u + i * 7u); }
static void kick(isa8888_bridge *br, unsigned seq, uint32_t a)
{
  uint32_t i;
  for (i = 0; i < 512; ++i) ram[0x1000 + i] = pat(seq, i);
  isa8888_dma_mask_event(br, 1, 1);
  memset(&dma, 0, sizeof(dma));
  dma.dir = 2;
  dma.base_addr = dma.cur_addr = 0x1000;
  dma.base_count = dma.cur_count = 511;
  gf1(br, 0x42, (uint16_t)(a >> 4));
  isa8888_io_write(br, 0x343, 0x41);
  isa8888_io_write(br, 0x345, 0x21);
  for (i = 0; i < 512; ++i) ram[0x1000 + i] = 0xEE;   /* the data is taken at the kick */
}
static void voice(isa8888_bridge *br, unsigned v, uint32_t from, uint32_t to, uint8_t ctrl)
{
  isa8888_io_write(br, 0x342, (uint8_t)v);
  gf1(br, 0x02, (uint16_t)(from >> 7)); gf1(br, 0x03, (uint16_t)(from << 9));
  gf1(br, 0x04, (uint16_t)(to >> 7)); gf1(br, 0x05, (uint16_t)(to << 9));
  gf1(br, 0x0A, (uint16_t)(from >> 7)); gf1(br, 0x0B, (uint16_t)(from << 9));
  isa8888_io_write(br, 0x343, 0x00);
  isa8888_io_write(br, 0x345, ctrl);
}
/* uploads armed so far */
static uint32_t armed(void)
{
  isa8888_share_stats s;
  isa8888_share_get_stats(sh, &s);
  return s.card_turns;
}

/* A game that waits for the terminal count before its next upload: during a
   floppy track only the upload waits, never the game. */
static void test_deferred(void)
{
  isa8888_config cfg;
  isa8888_host host;
  isa8888_bridge *br;
  isa8888_floppy *f;
  isa8888_fdc_sim_stats st;
  isa8888_share_stats ss;
  isa8888_stats bs;
  pthread_t ft;
  unsigned ups = 0, bad = 0, polls = 0, i, how, early = 0;
  uint64_t t0, dt, stall = 0;
  uint32_t a, n0, n1;
  uint8_t v;
  if (open_all(1, 0)) return;
  f = floppy_new();
  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.dma = 1; cfg.gus_upload_ddma = 1; cfg.gus_async = 1;
  CHECK(isa8888_config_parse_ports(&cfg, "240-24f,340-347", 0x8000) == 0);
  memset(&host, 0, sizeof(host));
  host.raise_irq = h_irq; host.lower_irq = h_irq; host.dma_get = h_get; host.dma_set = h_set;
  host.mem_read = h_mem; host.log = h_log; host.job_start = h_start; host.job_done = h_done;
  br = isa8888_create(&cfg, &card, &host);
  CHECK(br != NULL && f != NULL);
  if (!br || !f) return;
  for (; ups < 33; ++ups) {        /* the first 32 always make the game wait */
    kick(br, ups, 0x10000u);
    isa8888_finish_upload(br);
  }
  fl_done = 0; fl_bad = 0; fl_sectors = 54;
  pthread_create(&ft, NULL, floppy_main, f);
  while (!__atomic_load_n(&fl_done, __ATOMIC_SEQ_CST)) {
    a = 0x10000u + (ups % 64u) * 512u;
    kick(br, ups, a);
    for (i = 0; i < 2000; ++i) {
      t0 = raw.now_us(raw.ctx);
      isa8888_tick(br);
      isa8888_io_write(br, 0x343, 0x41);
      v = isa8888_io_read(br, 0x345);
      isa8888_io_read(br, 0x246);
      voice(br, i & 7u, 0x40000u, 0x40100u, 0x00);     /* plays from elsewhere: no wait */
      dt = raw.now_us(raw.ctx) - t0;
      if (dt > stall) stall = dt;
      ++polls;
      if (v & 0x40) break;
      raw.sleep_ms(raw.ctx, 1);
    }
    CHECK(i < 2000);
    for (i = 0; i < 512; i += 73)
      if (peek(br, a + i) != pat(ups, i)) ++bad;
    ++ups;
  }
  pthread_join(ft, NULL);
  isa8888_finish_upload(br);
  isa8888_get_stats(br, &bs);
  isa8888_share_get_stats(sh, &ss);
  printf("  only the upload waits: %u uploads, %u waited for the floppy (longest %u ms), the game's longest stop %u us in %u rounds\n",
         ups, bs.gus_deferred, ss.card_wait_max_ms, (unsigned)stall, polls);
  CHECK(fl_bad == 0 && bad == 0 && bs.gus_deferred > 0 && bs.gus_deferred_joins == 0);
  CHECK(ss.card_waits == bs.gus_deferred && bs.gus_deferred_us > 0 && bs.gus_deferred_max_us / 1000u + 20u > ss.card_wait_max_ms);
  CHECK(bs.ddma_arms == ups && bs.ddma_timeouts == 0 && bs.ddma_fallbacks == 0);
  CHECK(ss.card_wait_max_ms > 50 && stall < 50000u);

  /* what needs the upload still waits for it.  A floppy track of our own holds the turn. */
  for (how = 0; how < 8; ++how) {
    static const char *const what[] = {"a DRAM read in its range", "a voice that plays it", "a write to 42h",
                                       "a new 8237 setup", "a DRAM read elsewhere", "a 16-bit voice that plays it",
                                       "a voice stop", "finish_upload"};
    static const int needs[] = {1, 1, 1, 1, 0, 1, 0, 1};
    pthread_t t;
    a = 0x10000u + how * 512u;
    fl_done = 0; fl_sectors = 18;
    isa8888_floppy_flush(f);
    pthread_create(&t, NULL, floppy_main, f);
    for (i = 0; i < 400; ++i) {   /* until one comes during a track */
      n0 = armed();
      kick(br, ups++, a);
      if (armed() == n0) break;
      isa8888_finish_upload(br);
      raw.sleep_ms(raw.ctx, 1);
    }
    CHECK(i < 400);
    n0 = armed();
    switch (how) {
    case 0: if (peek(br, a + 100) != pat(ups - 1, 100)) ++early; break;
    case 1: voice(br, 3, a + 200, a + 300, 0x00); break;
    case 2: gf1(br, 0x42, 0x2000); break;
    case 3: isa8888_dma_mask_event(br, 1, 1); break;
    case 4: peek(br, 0x50000u); break;
    case 5: voice(br, 3, (a & 0xC0000u) | ((a & 0x3FFFFu) >> 1), ((a & 0x3FFFFu) >> 1) + 20u, 0x04); break;
    case 6: voice(br, 3, a, a + 100, 0x03); break;
    default: isa8888_finish_upload(br); break;
    }
    n1 = armed();   /* no tick here: only the access itself can start it */
    if ((n1 - n0) != (uint32_t)needs[how]) printf("  %s: %u waits\n", what[how], (unsigned)(n1 - n0));
    CHECK(n1 - n0 == (uint32_t)needs[how]);
    isa8888_finish_upload(br);
    if (how != 2 && peek(br, a + 73) != pat(ups - 1, 73)) ++early;
    pthread_join(t, NULL);
  }
  CHECK(early == 0 && fl_bad == 0 && !isa8888_is_dead(br));
  isa8888_destroy(br);
  isa8888_floppy_destroy(f);
  isa8888_share_get_stats(sh, &ss);
  isa8888_fdc_sim_get_stats(&sim, &st);
  if (st.rule_breaks) printf("  rule break: %s\n", st.first_break);
  CHECK(st.rule_breaks == 0 && st.accesses_after_stop == 0 && !st.stopped && !ss.stopped && min_gap >= 20);
  close_all();
}

/* DOS: the floppy driver cannot go on while the game's interrupt handler waits,
   so an upload the game needs at once goes out by port writes. */
static int stuck_asked;
static int stuck(void *c) { (void)c; ++stuck_asked; return 1; }
static void test_stuck(void)
{
  isa8888_config cfg;
  isa8888_host host;
  isa8888_bridge *br;
  isa8888_stats bs;
  unsigned i, bad = 0;
  int gone = 0;
  uint8_t v;
  if (open_all(1, 0)) return;
  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.dma = 1; cfg.gus_upload_ddma = 1; cfg.gus_async = 1;
  CHECK(isa8888_config_parse_ports(&cfg, "240-24f,340-347", 0x8000) == 0);
  memset(&host, 0, sizeof(host));
  host.raise_irq = h_irq; host.lower_irq = h_irq; host.dma_get = h_get; host.dma_set = h_set;
  host.mem_read = h_mem; host.log = h_log; host.job_start = h_start; host.job_done = h_done;
  card.arm_stuck = stuck;
  br = isa8888_create(&cfg, &card, &host);
  CHECK(br != NULL);
  if (!br) return;
  kick(br, 1, 0x20000u);
  isa8888_finish_upload(br);
  fdc.port_write(fdc.ctx, 0x87F2, 0x0C);
  CHECK(fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == 0);
  fdc.sleep_ms(fdc.ctx, 1);
  kick(br, 2, 0x21000u);
  isa8888_get_stats(br, &bs);
  CHECK(bs.gus_deferred == 1 && stuck_asked == 0);
  isa8888_tick(br);
  for (i = 0; i < 512; ++i)
    if (peek(br, 0x21000u + i) != pat(2, i)) ++bad;
  isa8888_get_stats(br, &bs);
  isa8888_io_write(br, 0x343, 0x41);
  v = isa8888_io_read(br, 0x345);
  CHECK(bad == 0 && stuck_asked == 1 && bs.pio_uploads == 1 && bs.ddma_arms == 1 && (v & 0x40));
  CHECK(fdc.ddma_finish(fdc.ctx, &gone) == 0 && !gone);
  kick(br, 3, 0x22000u);
  isa8888_finish_upload(br);
  isa8888_get_stats(br, &bs);
  CHECK(peek(br, 0x22000u) == pat(3, 0) && bs.ddma_arms == 2 && stuck_asked == 1);
  printf("  an upload that cannot wait: %u by the CPU, %u of 512 bytes wrong\n", (unsigned)bs.pio_uploads, bad);
  isa8888_destroy(br);
  close_all();
}

/* A run of 300 writes to the sound card, with and without pictures going out;
   and pictures while a program never leaves the card alone. */
static void test_gfx_last(void)
{
  uint64_t t[2], t0;
  uint32_t before;
  unsigned k, i;
  pthread_t gt;
  isa8888_share_stats ss;
  if (open_all(1, 0)) return;
  gfx_stop = 0; gfx_sent = gfx_sent_sum = gfx_errs = gfx_late = 0;
  for (k = 0; k < 2; ++k) {
    if (k) { pthread_create(&gt, NULL, gfx_main, NULL); raw.sleep_ms(raw.ctx, 20); }
    t[k] = 0;
    for (i = 0; i < 6000; ++i) {
      if (i % 300u == 0) raw.sleep_ms(raw.ctx, 3);
      t0 = raw.now_us(raw.ctx);
      CHECK(card.port_write(card.ctx, 0x8342, (uint8_t)i) == 0);
      while (raw.now_us(raw.ctx) - t0 < 3u) { }
      t[k] += raw.now_us(raw.ctx) - t0;
    }
  }
  before = __atomic_load_n(&gfx_words, __ATOMIC_SEQ_CST);
  t0 = raw.now_us(raw.ctx);
  while (raw.now_us(raw.ctx) - t0 < 100000u) card.port_write(card.ctx, 0x8342, 1);
  before = __atomic_load_n(&gfx_words, __ATOMIC_SEQ_CST) - before;
  __atomic_store_n(&gfx_stop, 1, __ATOMIC_SEQ_CST);
  pthread_join(gt, NULL);
  printf("  6000 writes to the sound card: %u ms alone, %u ms with pictures; %u picture writes in 100 ms without a break\n",
         (unsigned)(t[0] / 1000u), (unsigned)(t[1] / 1000u), (unsigned)before);
  CHECK(t[1] < t[0] * 3u + 20000u && before >= 100u);

  /* a call of 25 ms, and nothing after it */
  gfx_slow = 25000;
  CHECK(gfx.port_write32(gfx.ctx, 0x86AC, 5) != 0);
  gfx_slow = 0;
  isa8888_share_get_stats(sh, &ss);
  CHECK(ss.stopped && card.port_write(card.ctx, 0x8342, 1) != 0 && gfx.port_write32(gfx.ctx, 0x86AC, 5) != 0);
  close_all();
}

int main(int ac, char **av)
{
  uint32_t i;
  uint8_t v = 0, b[512];
  int gone = 0;
  isa8888_floppy *f;
  isa8888_share_stats ss;
  isa8888_fdc_sim_stats st;
  isa8888_port_op op[3] = {{0x8342, 1, 0, 1}, {0x8344, 2, 0, 0x1234}, {0x8343, 1, 0, 2}};
  (void)av;
  verbose = ac > 1;
  for (i = 0; i < sizeof(disk); ++i) disk[i] = (uint8_t)(i / 512u * 7u + i);

  test_threads(1);
  test_threads(0);
  test_deferred();
  test_stuck();
  test_gfx_last();

  /* the turn after a track is kept for an upload that asked, but not for good */
  if (open_all(0, 0) == 0) {
    uint64_t t0;
    card.port_read(card.ctx, 0x8246, &v);
    CHECK(card.arm_ready(card.ctx) == 1);
    CHECK(card.ddma_arm_start(card.ctx, 1, 512, 0) == 0 && card.ddma_finish(card.ctx, &gone) == 0);
    fdc.port_write(fdc.ctx, 0x87F2, 0x0C);
    CHECK(fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == 0);
    CHECK(card.arm_ready(card.ctx) == 0);
    fdc.sleep_ms(fdc.ctx, 30);
    CHECK(fdc.ddma_finish(fdc.ctx, &gone) == 0);
    t0 = raw.now_us(raw.ctx);
    CHECK(fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == 0);         /* nobody came: 50 ms, then the floppy goes on */
    CHECK(raw.now_us(raw.ctx) - t0 >= 50000u && raw.now_us(raw.ctx) - t0 < 60000u);
    CHECK(card.arm_ready(card.ctx) == 0 && fdc.ddma_finish(fdc.ctx, &gone) == 0);
    CHECK(card.arm_ready(card.ctx) == 1 && card.ddma_arm_start(card.ctx, 1, 512, 0) == 0);
    CHECK(card.ddma_finish(card.ctx, &gone) == 0);
    t0 = raw.now_us(raw.ctx);
    CHECK(fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == 0 && raw.now_us(raw.ctx) - t0 < 2000u); /* it had its turn */
    CHECK(fdc.ddma_finish(fdc.ctx, &gone) == 0);
    isa8888_fdc_sim_get_stats(&sim, &st);
    isa8888_share_get_stats(sh, &ss);
    CHECK(st.rule_breaks == 0 && ss.card_waits == 1 && ss.card_wait_max_ms >= 80);
    close_all();
  }

  /* one thread, virtual time: turns, buffer parts, a finish without the turn */
  if (open_all(0, 0) == 0) {
    CHECK(card.dma_buf_size(card.ctx) == 56320 && fdc.dma_buf_size(fdc.ctx) == 9216);
    CHECK(card.dma_write(card.ctx, 56000, disk, 512) == -1 && fdc.dma_write(fdc.ctx, 9000, disk, 512) == -1);
    CHECK(fdc.dma_isa_offset(fdc.ctx, 9216) == 0 && fdc.dma_isa_offset(fdc.ctx, 9217) == 0xFFFFFFFFu);
    CHECK(fdc.dma_write(fdc.ctx, 0, disk + 512, 512) == 0 && card.dma_write(card.ctx, 0, disk, 512) == 0);
    CHECK(fdc.dma_read(fdc.ctx, 0, b, 512) == 0 && !memcmp(b, disk + 512, 512));
    card.port_write(card.ctx, 0x8246, 0);
    CHECK(card.ddma_arm_start(card.ctx, 1, 512, 0) == 0);         /* the guard read went first */
    CHECK(fdc.ddma_finish(fdc.ctx, &gone) == 0);                  /* not the floppy's to finish */
    isa8888_fdc_sim_get_stats(&sim, &st);
    CHECK(st.finishes == 0 && st.rule_breaks == 0);
    CHECK(card.ddma_finish(card.ctx, &gone) == 0 && !gone);
    CHECK(card.port_batch(card.ctx, op, 1) == 0 && batches == 1);
    /* a batch while a track comes in: single writes */
    fdc.port_write(fdc.ctx, 0x87F2, 0x0C);
    CHECK(fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == 0);
    fdc.port_write(fdc.ctx, 0x87F5, 0x08);
    fdc.sleep_ms(fdc.ctx, 1);
    CHECK(card.port_batch(card.ctx, op, 3) == 0 && batches == 1 && wide == 1);
    CHECK(card.ddma_finish(card.ctx, &gone) == 0);
    CHECK(fdc.ddma_finish(fdc.ctx, &gone) == 0 && !gone);         /* after card writes: a guard read first */
    isa8888_fdc_sim_get_stats(&sim, &st);
    isa8888_share_get_stats(sh, &ss);
    CHECK(st.rule_breaks == 0 && st.finishes == 2 && ss.guard_reads == 3);
    /* a stop from one side stops both */
    card.stop_all(card.ctx);
    CHECK(fdc.port_read(fdc.ctx, 0x87F4, &v) == -1 && card.port_read(card.ctx, 0x8246, &v) == -1);
    CHECK(net.mem_read(net.ctx, 0xD0000u, 1, &v, 1) == -1 && net.mem_write(net.ctx, 0xD0000u, 1, &v, 1) == -1);
    CHECK(net.port_read(net.ctx, 0x8300, &v) == -1 && net.port_write(net.ctx, 0x8300, 0) == -1 && !net.busy(net.ctx));
    CHECK(card.ddma_arm_start(card.ctx, 1, 512, 0) == -1 && fdc.ddma_arm_read(fdc.ctx, 2, 0, 512, 0) == -1);
    isa8888_fdc_sim_get_stats(&sim, &st);
    CHECK(st.stopped && st.accesses_after_stop == 0);
    close_all();
  }

  /* a finish the IT8888 does not answer */
  if (open_all(0, 0) == 0) {
    card.port_read(card.ctx, 0x8246, &v);
    CHECK(card.ddma_arm_start(card.ctx, 1, 512, 0) == 0);
    fin_dead = 1;
    CHECK(card.ddma_finish(card.ctx, &gone) != 0 && gone);
    CHECK(fdc.port_read(fdc.ctx, 0x87F4, &v) == -1);
    isa8888_fdc_sim_get_stats(&sim, &st);
    CHECK(st.stopped && st.accesses_after_stop == 0);
    close_all();
  }

  /* a slow access anywhere in a floppy read stops both, with nothing after it */
  for (i = 1; i < 400; i += 7) {
    if (open_all(0, i)) break;
    f = floppy_new();
    if (f) {
      int rc = isa8888_floppy_read(f, 0, b);
      isa8888_fdc_sim_get_stats(&sim, &st);
      CHECK(rc == ISA8888_FLOPPY_STOPPED || !st.stopped);
      CHECK(!st.stopped || card.port_read(card.ctx, 0x8246, &v) == -1);
      isa8888_floppy_destroy(f);
      isa8888_fdc_sim_get_stats(&sim, &st);
      CHECK(st.accesses_after_stop == 0 && st.rule_breaks == 0);
    }
    close_all();
  }

  /* a buffer that is not on a 64 KB boundary: refused */
  {
    isa8888_fdc_sim_opts so;
    isa8888_share_opts o;
    isa8888_share *s2;
    isa8888_backend c2, f2;
    char err[160] = "";
    memset(&so, 0, sizeof(so)); memset(&o, 0, sizeof(o));
    so.data = disk; so.data_len = sizeof(disk);
    CHECK(isa8888_fdc_sim_open(&sim, &so, err, sizeof(err)) == 0);
    raw = sim; raw.dma_isa_offset = odd_off;
    CHECK(isa8888_share_open(&s2, &raw, &o, &c2, &f2, err, sizeof(err)) == -1);
    raw = sim; raw.ddma_arm_start = NULL;
    CHECK(isa8888_share_open(&s2, &raw, &o, &c2, &f2, err, sizeof(err)) == -1);
    isa8888_fdc_sim_close(&sim);
  }
  printf(fails ? "test_share: %d FAILED\n" : "test_share: all passed\n", fails);
  return fails != 0;
}
