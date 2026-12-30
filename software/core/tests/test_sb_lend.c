/* SPDX-License-Identifier: MIT */
/* The Sound Blaster's session ring next to a card that needs the DMA now and
   then (backend dma_wanted / ring_ready): the simulated card plays, a floppy
   asks for its turn, and every byte the card takes must be the one the game's
   own DMA chip was at. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t g_now;
#define ISA8888_SIM_CLOCK() g_now
#define ISA8888_SIM_WAIT(us) (g_now += (us))
#include "../backends/sim/isa8888_backend_sim.c"

static int failures, checks;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++failures; printf("  FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static isa8888_backend be;
static isa8888_bridge *br;
static uint8_t mem[0x100000];
static isa8888_dma_state dma;
static int irqs, line, wanted, taken, armed, bad_arm, late_arm;
static uint32_t block, fill_next, phase;
static uint32_t lag_us;
static int by_hand;   /* the test itself moves wanted and taken */

static int (*sim_ring)(void *, unsigned, uint32_t);
static int (*sim_finish)(void *, int *);
static int t_ring(void *c, unsigned ch, uint32_t n)
{
  if (taken || wanted)
    ++bad_arm;
  armed = 1;
  return sim_ring(c, ch, n);
}
static int t_finish(void *c, int *gone) { armed = 0; return sim_finish(c, gone); }
/* mixer 82h gives FFh: one look in ff_each, or every one (1) */
static int (*sim_read)(void *, uint16_t, uint8_t *);
static unsigned ff_each, ff_n;
static int t_read(void *c, uint16_t p, uint8_t *v)
{
  int rc = sim_read(c, p, v);
  if (p == 0x8225 && ff_each && ++ff_n % ff_each == 0)
    *v = 0xFF;
  return rc;
}
static int t_wanted(void *c) { (void)c; return wanted; }
static int t_ready(void *c) { (void)c; return !wanted && !taken; }

static void h_raise(void *c, unsigned i) { (void)c; (void)i; ++irqs; line = 1; }
static void h_lower(void *c, unsigned i) { (void)c; (void)i; line = 0; }
static int h_get(void *c, unsigned ch, isa8888_dma_state *s) { (void)c; (void)ch; *s = dma; return 0; }
static void h_set(void *c, unsigned ch, const isa8888_dma_state *s) { (void)c; (void)ch; dma = *s; }
static void h_mem(void *c, uint32_t p, uint8_t *d, uint32_t n) { (void)c; memcpy(d, mem + p, n); }
static void h_log(void *c, int l, const char *m) { (void)c; if (l <= ISA8888_LOG_WARN) printf("  [%s]\n", m); }

static int oracle(void *c, uint64_t k, uint32_t slot)
{
  int64_t off; uint64_t view;
  (void)c;
  return isa8888_sb_ring_tap_slot(br, k, slot, &off, &view);
}

static void o8(uint16_t p, uint8_t v) { isa8888_io_write(br, p, v); g_now += 3; }
static uint8_t i8(uint16_t p) { uint8_t v = isa8888_io_read(br, p); g_now += 3; return v; }
static void dsp(uint8_t v)
{
  unsigned i;
  for (i = 0; i < 100000u && (i8(0x22C) & 0x80); ++i)
    if (i % 300u == 299u)
      isa8888_tick(br);
  o8(0x22C, v);
}

static void setup(int sb16)
{
  static isa8888_sim_opts o;
  isa8888_config cfg;
  isa8888_host h;
  memset(&o, 0, sizeof o);
  o.oracle = oracle; o.sb16 = sb16; o.ppm = -932;
  isa8888_sim_open(&be, &o);
  sim_ring = be.ddma_arm_ring; sim_finish = be.ddma_finish;
  be.ddma_arm_ring = t_ring; be.ddma_finish = t_finish;
  sim_read = be.port_read; be.port_read = t_read; ff_n = 0;
  be.dma_wanted = t_wanted; be.ring_ready = t_ready;
  isa8888_config_defaults(&cfg, ISA8888_CARD_SB);
  cfg.sb_ring = 1; cfg.sb_mixer_restore = 1; cfg.sb_clock_steer = 1; cfg.sb_mixer_0e_restore = 1; cfg.sb_tap = 1;
  cfg.sb_lag_us = lag_us; cfg.sb_lag_final = 1;
  isa8888_config_add_range(&cfg, 0x220, 0x22F, 0x8220);
  memset(&h, 0, sizeof h);
  h.raise_irq = h_raise; h.lower_irq = h_lower; h.dma_get = h_get; h.dma_set = h_set; h.mem_read = h_mem; h.log = h_log;
  br = isa8888_create(&cfg, &be, &h);
  memset(&dma, 0, sizeof dma);
  dma.masked = 1; dma.dir = 2;
  irqs = line = wanted = taken = armed = bad_arm = late_arm = 0;
}
static void done(void) { isa8888_destroy(br); isa8888_sim_close(&be); }

static void fill(uint32_t at, uint32_t n)
{
  while (n--) {
    unsigned square = (phase / 7) % 2;
    ++phase;
    mem[at++] = (uint8_t)(0x80 + 100 * square + phase % 23);
  }
}
static void chan(uint32_t at, uint32_t n, int autoi)
{
  dma.page_base = at & 0xF0000u; dma.base_addr = dma.cur_addr = (uint16_t)at;
  dma.base_count = dma.cur_count = (uint16_t)(n - 1u); dma.autoinit = (uint8_t)autoi; dma.masked = 0;
  isa8888_dma_mask_event(br, 1, 0);
}

/* The game's handler: the half that was just played gets new sound, and a
   single cycle starts again. */
static int single;
static void isr(void)
{
  line = 0;
  (void)i8(0x22E);
  if (single) {
    fill(0x20000, block);
    chan(0x20000, block, 0);
    dsp(0x14); dsp((uint8_t)(block - 1u)); dsp((uint8_t)((block - 1u) >> 8));
  } else {
    fill(0x20000u + fill_next * block, block);
    fill_next ^= 1u;
  }
}

/* ms of playing; every `each` ms the floppy wants a turn of `turn` ms.  Returns the longest wait for one. */
static unsigned play(unsigned ms, unsigned each, unsigned turn)
{
  uint64_t end = g_now + ms * 1000u, next = g_now + each * 1000u, asked = 0, till = 0;
  unsigned worst = 0;
  while (g_now < end) {
    uint64_t t = g_now;
    if (each && !wanted && !taken && g_now >= next) { wanted = 1; asked = g_now; }
    if (wanted && !armed && !by_hand) {
      unsigned w = (unsigned)((g_now - asked) / 1000u);
      if (w > worst) worst = w;
      wanted = 0; taken = 1; till = g_now + turn * 1000u;
    }
    if (taken && !by_hand && g_now >= till) { taken = 0; next = g_now + each * 1000u; }
    if (taken && armed) ++bad_arm;
    isa8888_tick(br);
    if (line) isr();
    if (g_now < t + 977u) g_now = t + 977u;
  }
  return worst;
}

static void run(const char *name, int sb16, int how, unsigned each, unsigned turn)
{
  isa8888_sim_stats st; isa8888_stats s;
  unsigned w, want;
  uint64_t t0;
  setup(sb16); by_hand = 0;
  block = 512; fill_next = 0; phase = 0; single = how == 1;
  fill(0x20000, 1024);
  o8(0x226, 1); g_now += 10; o8(0x226, 0);
  dsp(0xD1);
  if (sb16) { dsp(0x41); dsp(0x56); dsp(0x22); } else { dsp(0x40); dsp(0xA6); }
  if (how == 1) { chan(0x20000, block, 0); dsp(0x14); dsp(0xFF); dsp(1); }
  else {
    chan(0x20000, 1024, 1);
    if (sb16) { dsp(0xC6); dsp(0); dsp(0xFF); dsp(1); }
    else { dsp(0x48); dsp(0xFF); dsp(1); dsp(how == 2 ? 0x90 : 0x1C); }
  }
  t0 = g_now;
  w = play(20000, each, turn);
  isa8888_sim_get_stats(&be, &st);
  isa8888_get_stats(br, &s);
  want = (unsigned)((g_now - t0) / 1000u * (sb16 ? 22050u : 11111u) / 1000u / block);
  printf("  %s: floppy %u ms every %u ms: %u pauses (longest %u ms), %u starts held, IRQs %u of %u without it, waits up to %u ms, "
         "%llu bytes, %llu compared, %llu wrong in %u runs, %u finishes while asking, %llu stalled\n", name, turn, each,
         s.sb_ring_pauses, s.sb_ring_away_ms_max, s.sb_ring_held, irqs, want, w, (unsigned long long)st.played,
         (unsigned long long)st.compared, (unsigned long long)st.mismatched, st.mismatch_runs, st.finish_asking, (unsigned long long)st.stalled);
  CHECK(!isa8888_is_dead(br), "%s: the bridge gave up", name);
  CHECK(bad_arm == 0, "%s: two channels at once (%d)", name, bad_arm);
  CHECK(st.finish_asking == 0 && st.stalled == 0, "%s: the card asked with no channel", name);
  CHECK(st.compared > st.played / 2u && st.mismatched * 200u < st.compared, "%s: wrong sound", name);
  CHECK(irqs == (int)st.irqs || irqs + 1 == (int)st.irqs, "%s: IRQs %d, the card had %u", name, irqs, st.irqs);
  CHECK(w < 60, "%s: the floppy waited %u ms", name, w);
  if (!each) CHECK(s.sb_ring_rests == 0 && irqs + 2 >= (int)want, "%s: rests with nobody asking", name);
  else CHECK(s.sb_ring_rests >= 20000u / (each + turn + 60u), "%s: only %u rests", name, s.sb_ring_rests);
  /* the game stops: the ring is given back after two seconds */
  o8(0x226, 1); g_now += 10; o8(0x226, 0);
  wanted = taken = 0; by_hand = 1;
  play(2500, 0, 0);
  CHECK(!armed, "%s: still armed with the card idle", name);
  /* and again with the ring away, the floppy at it */
  taken = 1; irqs = 0;
  if (how == 1) single = 0;
  fill(0x20000, 1024); fill_next = 0;
  dsp(0x40); dsp(0xA6);
  chan(0x20000, 1024, 1);
  dsp(0x48); dsp(0xFF); dsp(1); dsp(0x1C);
  CHECK(!armed, "%s: armed over the floppy", name);
  CHECK(i8(0x22C) & 0x80, "%s: a start that waits looks busy", name);
  play(100, 0, 0);
  CHECK(irqs == 0, "%s: IRQs with no sound", name);
  taken = 0;
  play(1000, 0, 0);
  CHECK(armed && irqs >= 19, "%s: did not start (%d IRQs)", name, irqs);
  /* the game pauses it itself while the ring is away: it stays paused */
  taken = 0; wanted = 1; play(30, 0, 0); CHECK(!armed, "%s: not let go", name);
  wanted = 0; taken = 1; dsp(0xD0); taken = 0; irqs = 0; play(300, 0, 0);
  CHECK(irqs == 0, "%s: plays on after the game's own pause", name);
  dsp(0xD4); play(500, 0, 0);
  CHECK(irqs >= 9, "%s: does not play on (%d)", name, irqs);
  isa8888_sim_get_stats(&be, &st);
  CHECK(st.finish_asking == 0 && bad_arm == 0, "%s: asked with no channel at the end", name);
  done();
}

/* 14h, one block after the other: how much of the time is sound?  A look that fails must not
   cost the card's interrupts for good: from time only, each block ends 5 ms late. */
static void ff_run(const char *name, unsigned each, int told)
{
  isa8888_stats s;
  setup(1); by_hand = 0; ff_each = each;
  block = 512; fill_next = 0; phase = 0; single = 1;
  fill(0x20000, 1024);
  o8(0x226, 1); g_now += 10; o8(0x226, 0);
  dsp(0xD1); dsp(0x40); dsp(0xA6);
  chan(0x20000, block, 0); dsp(0x14); dsp(0xFF); dsp(1);
  play(20000, 0, 0);
  isa8888_get_stats(br, &s);
  printf("  %s: %d IRQs in 20 s, %u told by the card, %u by the clock, %u times FFh\n", name, irqs, s.sb_irq_card, s.sb_irq_timed, s.sb_mixer_ff);
  if (told) CHECK(irqs >= 415 && s.sb_irq_timed * 10u < s.sb_irq_card, "%s: the card is not listened to", name);
  else CHECK(irqs >= 370 && s.sb_mixer_ff == 64u, "%s: not given up, or no sound", name);
  ff_each = 0;
  done();
}

int main(void)
{
  printf("The Sound Blaster lends its DMA\n");
  for (lag_us = 0; lag_us <= 3000u; lag_us += 3000u) {
  printf(" the card %u us behind the game's DMA chip\n", lag_us);
  run("auto-init, nobody asks", 0, 0, 0, 0);
  run("auto-init", 0, 0, 300, 200);
  run("auto-init, often", 0, 0, 40, 25);
  run("high speed", 0, 2, 300, 200);
  run("single cycle", 0, 1, 300, 200);
  run("single cycle, often", 0, 1, 37, 20);
  run("SB16", 1, 0, 300, 200);
  }
  ff_run("14h, mixer fine", 0, 1);
  ff_run("14h, one look in 32 gives FFh", 32, 1);
  ff_run("14h, always FFh", 1, 0);
  printf("test_sb_lend: %d checks, %d failed\n", checks, failures);
  return failures != 0;
}
