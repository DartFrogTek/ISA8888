/* SPDX-License-Identifier: MIT */
/* isa8888_dosfront with two cards: a game on real DOS that plays on a Sound
   Blaster (IRQ 5, DMA 3) and an UltraSound (IRQ 7, DMA 1) on one simulated
   ISA8888, through caught port accesses only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_dosfront.h"
#include "../cards/isa8888_pair.h"
#include "../backends/sim/isa8888_backend_sim.h"
#include "../backends/sim/isa8888_fdc_sim.h"
#include "../backends/sim/isa8888_pair_sim.h"

static int fails, checks;
#define CHECK(c) do { ++checks; if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t ram[1 << 20], disk[368640];
static isa8888_pair_sim ps;
static isa8888_backend raw, sbe, gbe;
static isa8888_pair *pair;
static isa8888_dosfront *f;
static unsigned irqs[16], up_irqs, nested, inside, warnings, open_irqs, pc_unmasked;
static int handler_ticks;
static uint8_t pc_mask;

static void out(uint16_t p, uint8_t v) { isa8888_dosfront_out(f, p, 1, v); }
static uint8_t in(uint16_t p) { return (uint8_t)isa8888_dosfront_in(f, p, 1); }

static int e_open(void *c, unsigned irq) { (void)c; return (int)(open_irqs >> irq & 1u); }
static void e_call(void *c, unsigned irq)
{
  (void)c;
  nested += inside;
  inside = 1;
  ++irqs[irq & 15u];
  if (handler_ticks) isa8888_dosfront_tick(f);
  if (irq == 5) {
    (void)in(0x22E);
  } else if (irq == 7) {
    uint8_t s = in(0x246);
    if (s & 0x80) {
      out(0x343, 0x41);
      if (in(0x345) & 0x40) ++up_irqs;
    }
  }
  inside = 0;
}
static void e_mem(void *c, uint32_t a, uint8_t *d, uint32_t n) { (void)c; memcpy(d, ram + a, n); }
static void e_log(void *c, int l, const char *m) { (void)c; if (l <= ISA8888_LOG_WARN) { ++warnings; printf("    > %s\n", m); } }
static uint8_t e_in(void *c, uint16_t p) { (void)c; return p == 8 ? 0x55 : (uint8_t)(0x90 + p); }
static void e_out(void *c, uint16_t p, uint8_t v)
{
  (void)c;
  if (p == 0x0A) pc_mask = (uint8_t)((v & 4) ? pc_mask | 1u << (v & 3) : pc_mask & ~(1u << (v & 3)));
  if (p == 0x0F) pc_mask = v & 15;
  if (p == 0x0E) pc_mask = 0;
  if (p == 0x0D) pc_mask = 15;
  pc_unmasked += (pc_mask & 0x0A) != 0x0A;
}

static uint32_t slice;
static int start(void)
{
  isa8888_fdc_sim_opts fo;
  isa8888_config a, b, bad;
  isa8888_dosfront_env e;
  char err[160] = "";
  memset(&ps, 0, sizeof ps);
  memset(&fo, 0, sizeof fo);
  memset(irqs, 0, sizeof irqs);
  up_irqs = nested = inside = warnings = pc_unmasked = 0;
  open_irqs = 0xFFFF;
  pc_mask = 0x0F;
  fo.data = disk; fo.data_len = sizeof disk; fo.gus_base = 0x8240; fo.real_time = 1;
  if (isa8888_sim_open(&ps.sb, NULL) || isa8888_fdc_sim_open(&ps.gus, &fo, err, sizeof err)) { printf("  sim: %s\n", err); ++fails; return -1; }
  ps.sb_base = 0x8220;
  isa8888_pair_sim_open(&ps, &raw);
  CHECK(isa8888_pair_open(&pair, &raw, 0x8240, 0, &sbe, &gbe) == 0);
  memset(&e, 0, sizeof e);
  e.irq_open = e_open; e.irq_call = e_call; e.mem_read = e_mem; e.log = e_log;
  e.port_in = e_in; e.port_out = e_out;
  isa8888_config_defaults(&a, ISA8888_CARD_SB);
  a.irq = 5; a.dma = 3; a.sb_ring = 1;
  isa8888_config_add_range(&a, 0x220, 0x22F, 0x8220);
  f = isa8888_dosfront_create(&a, &sbe, &e);
  isa8888_config_defaults(&b, ISA8888_CARD_GUS);
  b.irq = 7; b.dma = 1; b.gus_upload_ddma = 1; b.gus_rule6_read = 1; b.gus_pio_max = 256; b.gus_pio_slice_us = slice;
  isa8888_config_add_range(&b, 0x240, 0x24F, 0x8240);
  isa8888_config_add_range(&b, 0x340, 0x347, 0x8340);
  CHECK(f != NULL && isa8888_dosfront_bridge2(f) == NULL);
  if (!f) return -1;
  bad = b; bad.irq = 5;
  CHECK(isa8888_dosfront_add(f, &bad, &gbe) != 0);     /* the same IRQ */
  bad = b; bad.dma = 3;
  CHECK(isa8888_dosfront_add(f, &bad, &gbe) != 0);     /* the same channel */
  CHECK(isa8888_dosfront_add(f, &b, &gbe) == 0);
  CHECK(isa8888_dosfront_add(f, &b, &gbe) != 0);       /* two at most */
  return isa8888_dosfront_bridge2(f) ? 0 : -1;
}
static void stop(void)
{
  isa8888_pair_stats st;
  isa8888_fdc_sim_stats fs;
  isa8888_dosfront_stats d;
  isa8888_pair_get_stats(pair, &st);
  isa8888_fdc_sim_get_stats(&ps.gus, &fs);
  isa8888_dosfront_get_stats(f, &d);
  CHECK(!isa8888_is_dead(isa8888_dosfront_bridge(f)) && !isa8888_is_dead(isa8888_dosfront_bridge2(f)));
  CHECK(st.ww_during_sb == 0 && ps.ww == 0 && ps.bad_arm == 0 && ps.bad_last == 0 && fs.rule_breaks == 0 && !st.stopped);
  CHECK(d.reentered == 0 && nested == 0 && warnings == 0 && pc_unmasked == 0);
  CHECK(d.irqs == irqs[5] + irqs[7] && d.irqs2 == irqs[7]);
  isa8888_dosfront_destroy(f);
  CHECK(ps.armed == 0);
  isa8888_pair_close(pair);
  isa8888_fdc_sim_close(&ps.gus);
  isa8888_sim_close(&ps.sb);
}
static void ms(unsigned n) { while (n--) { raw.sleep_ms(raw.ctx, 1); isa8888_dosfront_tick(f); } }

static void gf1(uint8_t reg, uint16_t v) { out(0x343, reg); isa8888_dosfront_out(f, 0x344, 2, v); }
static uint8_t peek(uint32_t a)
{
  gf1(0x43, (uint16_t)a);
  out(0x343, 0x44);
  out(0x345, (uint8_t)(a >> 16));
  return in(0x347);
}
static void chan(unsigned ch, uint8_t mode, uint16_t page_port, uint32_t phys, uint32_t n)
{
  out(0x0A, (uint8_t)(4 | ch));
  out(0x0C, 0);
  out(0x0B, (uint8_t)(mode | ch));
  out((uint16_t)(ch * 2), (uint8_t)phys);
  out((uint16_t)(ch * 2), (uint8_t)(phys >> 8));
  out(page_port, (uint8_t)(phys >> 16));
  out((uint16_t)(ch * 2 + 1), (uint8_t)(n - 1));
  out((uint16_t)(ch * 2 + 1), (uint8_t)((n - 1) >> 8));
  out(0x0A, (uint8_t)ch);
}
static void upload(uint32_t a, uint32_t n, unsigned seed)
{
  uint32_t i;
  for (i = 0; i < n; ++i) ram[0x41000 + i] = (uint8_t)(seed + i * 7u);
  chan(1, 0x48, 0x83, 0x41000, n);
  gf1(0x42, (uint16_t)(a >> 4));
  out(0x343, 0x41);
  out(0x345, 0x21);
}
static unsigned wrong(uint32_t a, uint32_t n, unsigned seed)
{
  uint32_t i;
  unsigned bad = 0;
  for (i = 0; i < n; i += 11) bad += peek(a + i) != (uint8_t)(seed + i * 7u);
  return bad;
}
static void dsp(uint8_t v) { out(0x22C, v); }
static void play(void)
{
  uint32_t i;
  for (i = 0; i < 4096; ++i) ram[0x52000 + i] = (uint8_t)(128 + (i & 63));
  chan(3, 0x58, 0x82, 0x52000, 4096);
  dsp(0xD1);
  dsp(0x40); dsp(256 - 45);                 /* 22222 Hz */
  dsp(0x48); dsp(0xFF); dsp(0x00);          /* 256 bytes a block */
  dsp(0x1C);
}

static void test_game(int ticks)
{
  isa8888_stats g, s;
  isa8888_sim_stats sc;
  unsigned i, n;
  uint8_t v;
  handler_ticks = ticks;
  if (start()) return;
  upload(0x10000, 2048, 3);                 /* before the Sound Blaster plays: by DMA */
  ms(30);
  CHECK(up_irqs == 1 && irqs[7] >= 1 && irqs[5] == 0);
  v = in(0x08);
  CHECK((v & 0x02) && !(v & 0x08) && (v & 0x05) == 0x05); /* our channel is through; 0 and 2 are the PC's own */
  CHECK(wrong(0x10000, 2048, 3) == 0);
  isa8888_get_stats(isa8888_dosfront_bridge2(f), &g);
  CHECK(g.ddma_arms == 1 && g.pio_uploads == 0);
  play();
  ms(100);
  CHECK(irqs[5] >= 6 && irqs[5] <= 10);      /* a block takes 11.5 ms */
  n = irqs[5];
  for (i = 0; i < 600; ++i) {
    out(0x342, (uint8_t)(i & 15));
    gf1(0x09, (uint16_t)(i * 16u));
    if (i % 100 == 50) upload(0x20000u + i * 16u, 300, i);
    if (i % 100 == 60) CHECK(wrong(0x20000u + (i - 10u) * 16u, 300, i - 10u) == 0);
    if (i % 100 == 70) {                     /* the Sound Blaster's channel goes on under it */
      unsigned c;
      out(0x0C, 0);
      c = in(0x07);
      c |= (unsigned)in(0x07) << 8;
      CHECK(c < 4096u);
      CHECK(in(0x05) == 0x95);               /* channel 2 is the PC's */
      out(0x0C, 0);
    }
    ms(1);
  }
  CHECK(up_irqs == 7);
  CHECK(irqs[5] - n >= 45);
  isa8888_get_stats(isa8888_dosfront_bridge2(f), &g);
  isa8888_get_stats(isa8888_dosfront_bridge(f), &s);
  isa8888_sim_get_stats(&ps.sb, &sc);
  CHECK(g.ddma_arms == 1 && g.pio_uploads == 6 && g.pio_sliced == (slice ? 6u : 0u) && s.sb_ring_arms == 1 && sc.stalled == 0);
  n = irqs[5];
  open_irqs = 0xFFFF & ~(1u << 5);           /* the game masks one: the other goes on */
  upload(0x30000, 200, 1);
  ms(40);
  CHECK(irqs[5] == n && up_irqs == 8);
  open_irqs = 0xFFFF;
  ms(20);
  CHECK(irqs[5] > n);
  printf("  %s: %u Sound Blaster and %u UltraSound interrupts, %u bytes played, %u uploads by DMA, %u by the CPU\n",
         ticks ? "clock ticks inside the handlers" : "one after the other", irqs[5], irqs[7], (unsigned)sc.played,
         (unsigned)g.ddma_arms, (unsigned)g.pio_uploads);
  stop();
}

/* An upload in slices next to a playing Sound Blaster, and a program that does
   not wait for its end: it reads and writes the card's memory, selects other
   registers, and starts the next upload. */
static void test_slices(void)
{
  isa8888_stats g;
  static uint8_t want[0x8000];
  unsigned i, k, bad = 0, n = 0, longest = 0;
  uint64_t t;
  handler_ticks = 0;
  if (start()) return;
  for (i = 0; i < sizeof want; ++i) want[i] = 0;
  upload(0, 0x7000, 0);                      /* the memory as it is known */
  for (i = 0; i < 0x7000; ++i) want[i] = (uint8_t)(i * 7u);
  for (i = 0; i < 40 && up_irqs == 0; ++i) ms(50);
  CHECK(up_irqs == 1);
  play();
  for (k = 1; k <= 30; ++k) {
    uint32_t a = (k * 0x1D3u % 0x60u) * 0x100u, len = 300u + k * 13u, p;
    t = raw.now_us(raw.ctx);
    upload(a, len, k * 31u);                 /* the one before may still be on its way */
    t = raw.now_us(raw.ctx) - t;
    for (i = 0; i < len; ++i) want[a + i] = (uint8_t)(k * 31u + i * 7u);
    ms(k % 4u);
    out(0x342, (uint8_t)(k & 31u));
    gf1(0x09, (uint16_t)(k << 4));
    p = a + k % len;
    bad += peek(p) != want[p];               /* inside it: the end is waited for */
    p = 0x6800u + k;
    gf1(0x43, (uint16_t)p);
    out(0x343, 0x44);
    out(0x345, 0);
    ms(1);
    out(0x347, (uint8_t)k);                  /* a poke with a slice since the address */
    want[p] = (uint8_t)k;
    if (k % 3u == 0) {
      upload(a, len, k);
      for (i = 0; i < len; ++i) want[a + i] = (uint8_t)(k + i * 7u);
      t = raw.now_us(raw.ctx);
      ms(1);
      t = raw.now_us(raw.ctx) - t;
      if (t > longest) longest = (unsigned)t;
      out(0x343, 0x41);
      n += in(0x345) & 0x40 ? 1u : 0u;        /* not over yet */
    }
  }
  ms(300);
  for (i = 0; i < 0x7000; i += 7) bad += peek(i) != want[i];
  isa8888_get_stats(isa8888_dosfront_bridge2(f), &g);
  printf("  slices: %u uploads next to the sound, %u bytes wrong, a tick took %u us at most\n", (unsigned)g.pio_sliced, bad, longest);
  CHECK(bad == 0 && n == 0 && g.ddma_arms == 1 && g.pio_sliced == 40 && g.pio_uploads == 40);
  CHECK(longest < 5000u);
  stop();
}

int main(void)
{
  test_game(0);
  test_game(1);
  slice = 500;
  test_game(0);
  test_slices();
  if (fails) { printf("test_dosfront_pair: %d FAILED\n", fails); return 1; }
  printf("test_dosfront_pair: %d checks, all passed\n", checks);
  return 0;
}
