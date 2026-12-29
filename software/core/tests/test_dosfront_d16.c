/* SPDX-License-Identifier: MIT */
/* isa8888_dosfront with a Sound Blaster 16 on DMA 5: a game on real DOS sets up
   the PC's second DMA chip through caught ports, plays 8 and 16 bits in turn,
   and a floppy asks for the DMA meanwhile.  Every byte that the simulated card
   takes must be the one the game's DMA chip was at. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_now;
#define ISA8888_SIM_CLOCK() g_now
#define ISA8888_SIM_WAIT(us) (g_now += (us))
#include "../backends/sim/isa8888_backend_sim.c"
#include "../cards/isa8888_dosfront.h"

static int failures, checks;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; printf("  FAIL %d: %s\n", __LINE__, #c); } } while (0)

static isa8888_backend be;
static isa8888_dosfront *f;
static uint8_t mem[0x100000], pc_mask[2], pc_last[0x100];
static unsigned irqs, pc_unmasked, bad_arm, finishes;
static int wanted, taken, armed;
static uint32_t at, half, next_half, seq;
static int w16;

static int (*sim_ring)(void *, unsigned, uint32_t);
static int (*sim_finish)(void *, int *);
static int t_ring(void *c, unsigned ch, uint32_t n) { bad_arm += taken || armed; armed = (int)ch; return sim_ring(c, ch, n); }
static int t_finish(void *c, int *gone) { armed = 0; ++finishes; return sim_finish(c, gone); }
static int t_wanted(void *c) { (void)c; return wanted; }
static int t_ready(void *c) { (void)c; return !wanted && !taken; }
static int oracle(void *c, uint64_t k, uint32_t slot)
{
  int64_t off;
  uint64_t view;
  (void)c;
  return f ? isa8888_sb_ring_tap_slot(isa8888_dosfront_bridge(f), k, slot, &off, &view) : -1;
}

static void o8(uint16_t p, uint8_t v) { isa8888_dosfront_out(f, p, 1, v); g_now += 3; }
static uint8_t i8(uint16_t p) { uint8_t v = (uint8_t)isa8888_dosfront_in(f, p, 1); g_now += 3; return v; }
static void dsp(uint8_t v)
{
  unsigned i;
  for (i = 0; i < 100000u && (i8(0x22C) & 0x80); ++i)
    if (i % 300u == 299u)
      isa8888_dosfront_tick(f);
  o8(0x22C, v);
}
static void fill(uint32_t to, uint32_t n) { while (n--) { ++seq; mem[to++] = (uint8_t)(seq * 7u + (seq >> 8)); } }

static int e_open(void *c, unsigned irq) { (void)c; return irq == 5; }
static void e_call(void *c, unsigned irq)
{
  (void)c; (void)irq;
  ++irqs;
  o8(0x224, 0x82);
  CHECK(i8(0x225) & (w16 ? 2 : 1));
  (void)i8(w16 ? 0x22F : 0x22E);
  fill(at + next_half * half, half);
  next_half ^= 1u;
}
static void e_mem(void *c, uint32_t a, uint8_t *d, uint32_t n) { (void)c; memcpy(d, mem + a, n); }
static void e_log(void *c, int l, const char *m) { (void)c; if (l <= ISA8888_LOG_WARN) { ++failures; printf("  [%s]\n", m); } }
static uint8_t e_in(void *c, uint16_t p) { (void)c; return p == 0xD0 ? 0xDD : (uint8_t)(p ^ 0x5A); }
static void e_out(void *c, uint16_t p, uint8_t v)
{
  int k = p >= 0xC0;
  uint16_t r = k ? (uint16_t)((p - 0xC0) / 2) : p;
  (void)c;
  pc_last[p & 0xFF] = v;
  if (p >= 0x80 && !k)
    return;
  if (r == 0x0A) pc_mask[k] = (uint8_t)((v & 4) ? pc_mask[k] | 1u << (v & 3) : pc_mask[k] & ~(1u << (v & 3)));
  if (r == 0x0F) pc_mask[k] = v & 15;
  if (r == 0x0E) pc_mask[k] = 0;
  if (r == 0x0D) pc_mask[k] = 15;
  pc_unmasked += !(pc_mask[0] & 2) || !(pc_mask[1] & 2);
}

static uint64_t next, till;
static void play(unsigned ms, unsigned each, unsigned turn)
{
  uint64_t end = g_now + ms * 1000u;
  while (g_now < end) {
    uint64_t t = g_now;
    if (each && !wanted && !taken && g_now >= next) wanted = 1;
    if (wanted && !armed) { wanted = 0; taken = 1; till = g_now + turn * 1000u; }
    if (taken && g_now >= till) { taken = 0; next = g_now + each * 1000u; }
    isa8888_dosfront_tick(f);
    if (g_now < t + 977u) g_now = t + 977u;
  }
}

static void start(int bits, uint32_t where, uint32_t bytes)
{
  unsigned n = bits == 16 ? bytes / 4u : bytes / 2u;
  w16 = bits == 16;
  at = where; half = bytes / 2u; next_half = 0;
  fill(at, bytes);
  if (w16) {
    uint32_t w = at >> 1;
    o8(0xD4, 5); o8(0xD8, 0); o8(0xD6, 0x59);
    o8(0xC4, (uint8_t)w); o8(0xC4, (uint8_t)(w >> 8));
    o8(0x8B, (uint8_t)(at >> 16));
    o8(0xC6, (uint8_t)(bytes / 2u - 1u)); o8(0xC6, (uint8_t)((bytes / 2u - 1u) >> 8));
    o8(0xD4, 1);
  } else {
    o8(0x0A, 5); o8(0x0C, 0); o8(0x0B, 0x59);
    o8(0x02, (uint8_t)at); o8(0x02, (uint8_t)(at >> 8));
    o8(0x83, (uint8_t)(at >> 16));
    o8(0x03, (uint8_t)(bytes - 1u)); o8(0x03, (uint8_t)((bytes - 1u) >> 8));
    o8(0x0A, 1);
  }
  dsp(0x41); dsp(0x56); dsp(0x22);
  dsp(w16 ? 0xB6 : 0xC6); dsp(w16 ? 0x10 : 0x00); dsp((uint8_t)(n - 1u)); dsp((uint8_t)((n - 1u) >> 8));
}
static void reset(void)
{
  o8(0x226, 1); g_now += 10; o8(0x226, 0); g_now += 200;
  CHECK(i8(0x22A) == 0xAA);
}

int main(void)
{
  static isa8888_sim_opts o;
  isa8888_config cfg;
  isa8888_dosfront_env e;
  isa8888_sim_stats st, s1;
  isa8888_stats s;
  unsigned i, n;
  uint8_t old81;
  printf("A Sound Blaster 16 on DMA 5 through caught ports\n");
  pc_mask[0] = pc_mask[1] = 15;
  o.oracle = oracle; o.sb16 = 1; o.ppm = -932;
  isa8888_sim_open(&be, &o);
  old81 = ((sim_ctx *)be.ctx)->mix[0x81];
  sim_ring = be.ddma_arm_ring; sim_finish = be.ddma_finish;
  be.ddma_arm_ring = t_ring; be.ddma_finish = t_finish;
  be.dma_wanted = t_wanted; be.ring_ready = t_ready;
  isa8888_config_defaults(&cfg, ISA8888_CARD_SB);
  cfg.irq = 5; cfg.dma = 1; cfg.dma16 = 5;
  cfg.sb_ring = 1; cfg.sb_mixer_restore = 1; cfg.sb_clock_steer = 1; cfg.sb_mixer_0e_restore = 1; cfg.sb_tap = 1;
  cfg.sb_lag_us = 3000; cfg.sb_lag_final = 1;
  isa8888_config_add_range(&cfg, 0x220, 0x22F, 0x8220);
  memset(&e, 0, sizeof e);
  e.irq_open = e_open; e.irq_call = e_call; e.mem_read = e_mem; e.log = e_log; e.port_in = e_in; e.port_out = e_out;
  f = isa8888_dosfront_create(&cfg, &be, &e);
  CHECK(f != NULL);
  if (!f) return 1;
  /* which ports */
  for (i = 0xC0; i <= 0xDF; ++i) CHECK(isa8888_dosfront_owns(f, (uint16_t)i));
  CHECK(isa8888_dosfront_owns(f, 0x8B) && !isa8888_dosfront_owns(f, 0x8F) && !isa8888_dosfront_owns(f, 0xE0) && !isa8888_dosfront_owns(f, 0xBF));
  /* another channel of the PC's second chip goes on: 6 and 7, and the cascade */
  o8(0xD4, 2); CHECK(pc_last[0xD4] == 2 && !(pc_mask[1] & 4));
  CHECK(i8(0xC8) == (0xC8 ^ 0x5A));
  o8(0xDC, 0); CHECK(pc_mask[1] == 2);
  o8(0xDE, 0); CHECK(pc_mask[1] == 2);
  CHECK((i8(0xD0) & 0x22) == 0 && (i8(0xD0) & 0xDD) == 0xDD);
  o8(0xD4, 5);

  reset();
  for (i = 0; i < 6; ++i) {
    int bits = i & 1 ? 8 : 16;
    irqs = 0;
    start(bits, bits == 16 ? 0x21000u + 0x10000u * (i / 2u % 2u) : 0x40000u, 2048);
    CHECK(armed == (bits == 16 ? 5 : 1));
    play(2000, i >= 3 ? 300 : 0, 200);
    if (i < 3) {
      n = (bits == 16 ? 44100u : 22050u) * 2u / 1024u;
      CHECK(irqs + 4 >= n && irqs <= n + 2);
      /* the game's own look at the chip: the address is inside its buffer, in words */
      if (bits == 16) {
        unsigned w;
        o8(0xD8, 0); w = i8(0xC4); w |= (unsigned)i8(0xC4) << 8;
        CHECK(w >= ((at >> 1) & 0xFFFFu) && w < ((at >> 1) & 0xFFFFu) + 1024u);
      }
    } else {
      CHECK(irqs >= 20);
    }
    isa8888_sim_get_stats(&be, &s1);
    printf("  %2d bits%s: %u IRQs, %lu bytes so far, %lu compared, %lu wrong\n", bits, i >= 3 ? ", with a floppy" : "", irqs,
           (unsigned long)s1.played, (unsigned long)s1.compared, (unsigned long)s1.mismatched);
    reset();
  }
  /* starts at every point of the floppy's turn, the bits changing each time, with and without a reset */
  isa8888_sim_get_stats(&be, &s1);
  for (i = 0; i < 120; ++i) {
    int bits = i & 1 ? 8 : 16;
    if (i % 3u) reset();
    irqs = 0;
    start(bits, bits == 16 ? 0x21000u : 0x40000u, 2048);
    play(700u + i * 7u, 300, 200);
    if (irqs < 5) printf("  start %u (%d bits): %u IRQs\n", i, bits, irqs);
    CHECK(irqs >= 5);
  }
  reset();
  wanted = 0;
  isa8888_sim_get_stats(&be, &st);
  isa8888_get_stats(isa8888_dosfront_bridge(f), &s);
  printf("  %u of %u 16-bit starts on DMA 5, %u changes, %u pauses for the floppy\n", s.sb16_ch5_starts, s.sb16_w16_starts, s.sb16_ch_switches, s.sb_ring_pauses);
  CHECK(s.sb16_ch5_starts == 63 && s.sb16_w16_starts == 63 && s.sb_ring_pauses >= 6);
  CHECK(!isa8888_is_dead(isa8888_dosfront_bridge(f)));
  CHECK(bad_arm == 0 && pc_unmasked == 0 && st.finish_asking == 0 && st.stalled == 0);
  CHECK(st.compared > st.played / 2u && st.mismatched * 200u < st.compared);
  play(2500, 0, 0);
  CHECK(!armed);
  isa8888_dosfront_destroy(f);
  f = NULL;
  CHECK(!armed && ((sim_ctx *)be.ctx)->mix[0x81] == old81);
  isa8888_sim_close(&be);
  printf("test_dosfront_d16: %d checks, %d failed\n", checks, failures);
  return failures != 0;
}
