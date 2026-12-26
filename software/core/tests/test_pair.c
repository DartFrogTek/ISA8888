/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_pair: a Sound Blaster and an UltraSound, each
   with a bridge of its own, on one simulated ISA8888 (isa8888_pair_sim).  The
   simulated bridge checks one armed channel at a time, a card read before
   every arm and finish, and no two card writes in a row while the Sound
   Blaster's DMA runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_pair.h"
#include "../backends/sim/isa8888_backend_sim.h"
#include "../backends/sim/isa8888_fdc_sim.h"
#include "../backends/sim/isa8888_pair_sim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t ram[0x20000];
static isa8888_dma_state dma[4];
static unsigned irqs[16], errors;
static int h_get(void *c, unsigned ch, isa8888_dma_state *st) { (void)c; *st = dma[ch]; return 0; }
static void h_set(void *c, unsigned ch, const isa8888_dma_state *st) { (void)c; dma[ch] = *st; }
static void h_mem(void *c, uint32_t a, uint8_t *d, uint32_t n) { (void)c; memcpy(d, ram + a, n); }
static void h_raise(void *c, unsigned i) { (void)c; ++irqs[i]; }
static void h_lower(void *c, unsigned i) { (void)c; (void)i; }
static void h_log(void *c, int l, const char *m)
{
  (void)c;
  if (l == ISA8888_LOG_ERROR) { ++errors; printf("    > %s\n", m); }
}

static isa8888_pair_sim ps;
static isa8888_backend raw, sbe, gbe;
static isa8888_pair *pair;
static isa8888_bridge *sb, *gus;
static uint8_t disk[368640];
static uint32_t slow_us;   /* the next port read takes this long */
static int seen_slow;      /* what the driver's own timing says */
static int slow_rd(void *c, uint16_t p, uint8_t *v)
{
  if (slow_us) { raw.spin_us(c, slow_us); slow_us = 0; }
  return raw.port_read(c, p, v);
}
static int was_slow(void *c) { (void)c; return seen_slow; }

static int open_all(void)
{
  isa8888_fdc_sim_opts fo;
  isa8888_config cfg;
  isa8888_host host;
  isa8888_backend b;
  char err[160] = "";
  memset(&ps, 0, sizeof(ps));
  memset(&fo, 0, sizeof(fo));
  memset(irqs, 0, sizeof(irqs));
  memset(dma, 0, sizeof(dma));
  errors = 0; slow_us = 0; seen_slow = 0;
  fo.data = disk; fo.data_len = sizeof(disk); fo.gus_base = 0x8240; fo.real_time = 1;
  if (isa8888_sim_open(&ps.sb, NULL) || isa8888_fdc_sim_open(&ps.gus, &fo, err, sizeof(err))) { printf("  sim: %s\n", err); ++fails; return -1; }
  ps.sb_base = 0x8220;
  isa8888_pair_sim_open(&ps, &raw);
  b = raw;
  b.port_read = slow_rd;
  b.was_slow = was_slow;
  CHECK(isa8888_pair_open(&pair, &b, 0x8240, 0, &sbe, &gbe) == 0);
  memset(&host, 0, sizeof(host));
  host.raise_irq = h_raise; host.lower_irq = h_lower; host.dma_get = h_get; host.dma_set = h_set;
  host.mem_read = h_mem; host.log = h_log;
  isa8888_config_defaults(&cfg, ISA8888_CARD_SB);
  cfg.irq = 7; cfg.dma = 3; cfg.sb_ring = 1;
  CHECK(isa8888_config_parse_ports(&cfg, "220-22f", 0x8000) == 0);
  sb = isa8888_create(&cfg, &sbe, &host);
  isa8888_config_defaults(&cfg, ISA8888_CARD_GUS);
  cfg.irq = 5; cfg.dma = 1; cfg.gus_upload_ddma = 1; cfg.gus_async = 0; cfg.gus_rule6_read = 1; cfg.slow_stop_us = 20000;
  CHECK(isa8888_config_parse_ports(&cfg, "240-24f,340-347", 0x8000) == 0);
  gus = isa8888_create(&cfg, &gbe, &host);
  CHECK(sb != NULL && gus != NULL);
  return sb && gus ? 0 : -1;
}
static void close_all(void)
{
  isa8888_destroy(sb);
  isa8888_destroy(gus);
  isa8888_pair_close(pair);
  isa8888_fdc_sim_close(&ps.gus);
  isa8888_sim_close(&ps.sb);
}

static void gf1(uint8_t reg, uint16_t v)
{
  isa8888_io_write(gus, 0x343, reg);
  isa8888_io_write(gus, 0x344, (uint8_t)v);
  isa8888_io_write(gus, 0x345, (uint8_t)(v >> 8));
}
static uint8_t peek(uint32_t a)
{
  gf1(0x43, (uint16_t)a);
  isa8888_io_write(gus, 0x343, 0x44);
  isa8888_io_write(gus, 0x345, (uint8_t)(a >> 16));
  return isa8888_io_read(gus, 0x347);
}
static void upload(uint32_t a, uint32_t n, unsigned seed)
{
  uint32_t i;
  for (i = 0; i < n; ++i) ram[0x1000 + i] = (uint8_t)(seed + i * 7u);
  isa8888_dma_mask_event(gus, 1, 1);
  memset(&dma[1], 0, sizeof(dma[1]));
  dma[1].dir = 2;
  dma[1].base_addr = dma[1].cur_addr = 0x1000;
  dma[1].base_count = dma[1].cur_count = (uint16_t)(n - 1u);
  isa8888_dma_mask_event(gus, 1, 0);
  gf1(0x42, (uint16_t)(a >> 4));
  isa8888_io_write(gus, 0x343, 0x41);
  isa8888_io_write(gus, 0x345, 0x21);
  isa8888_tick(gus);
}
static unsigned wrong(uint32_t a, uint32_t n, unsigned seed)
{
  uint32_t i;
  unsigned bad = 0;
  for (i = 0; i < n; i += 13) bad += peek(a + i) != (uint8_t)(seed + i * 7u);
  return bad;
}
static void dsp(uint8_t v) { isa8888_io_write(sb, 0x22C, v); }
static void play(void)
{
  uint32_t i;
  for (i = 0; i < 4096; ++i) ram[0x8000 + i] = (uint8_t)(128 + (i & 63));
  memset(&dma[3], 0, sizeof(dma[3]));
  dma[3].dir = 2; dma[3].autoinit = 1;
  dma[3].base_addr = dma[3].cur_addr = 0x8000;
  dma[3].base_count = dma[3].cur_count = 4095;
  isa8888_dma_mask_event(sb, 3, 0);
  dsp(0xD1);
  dsp(0x40); dsp(256 - 45);                 /* 22222 Hz */
  dsp(0x48); dsp(0xFF); dsp(0x00);          /* 256 bytes a block */
  dsp(0x1C);
}

static void test_both(void)
{
  isa8888_pair_stats st;
  isa8888_stats gs, ss;
  isa8888_sim_stats sc;
  isa8888_fdc_sim_stats fs;
  unsigned i;
  if (open_all()) return;
  upload(0x10000, 2048, 3);                 /* before the Sound Blaster plays: by DMA */
  CHECK(wrong(0x10000, 2048, 3) == 0);
  isa8888_get_stats(gus, &gs);
  CHECK(gs.ddma_arms == 1 && gs.pio_uploads == 0 && ps.arms_gus == 1);
  play();
  CHECK(ps.arms_sb == 1);
  for (i = 0; i < 400; ++i) {               /* a game with both: notes, uploads and effects */
    isa8888_io_write(gus, 0x342, (uint8_t)(i & 15));
    gf1(0x09, (uint16_t)(i * 16u));
    if (i % 100 == 50) upload(0x20000u + i * 16u, 300, i);
    if (i % 100 == 60) CHECK(wrong(0x20000u + (i - 10u) * 16u, 300, i - 10u) == 0);
    isa8888_tick(sb);
    isa8888_tick(gus);
    if (i % 5 == 0) (void)isa8888_io_read(sb, 0x22E);
    raw.sleep_ms(raw.ctx, 1);
  }
  isa8888_get_stats(gus, &gs);
  isa8888_get_stats(sb, &ss);
  CHECK(!isa8888_is_dead(gus) && !isa8888_is_dead(sb));
  CHECK(gs.ddma_arms == 1 && gs.pio_uploads == 4 && gs.ddma_fallbacks == 0);
  CHECK(ss.sb_ring_arms == 1 && irqs[7] > 20);
  dsp(0xDA);
  isa8888_destroy(sb); sb = NULL;           /* lets go of the DMA */
  CHECK(ps.armed == 0);
  isa8888_sim_get_stats(&ps.sb, &sc);
  upload(0x30000, 1024, 9);                 /* and the UltraSound has it again */
  CHECK(wrong(0x30000, 1024, 9) == 0 && ps.arms_gus == 2);
  isa8888_pair_get_stats(pair, &st);
  isa8888_fdc_sim_get_stats(&ps.gus, &fs);
  if (fs.rule_breaks) printf("  rule break: %s\n", fs.first_break);
  printf("  both: %u GUS accesses during the Sound Blaster's DMA (%u writes, %u paced), %u Sound Blaster IRQs, %u bytes played, %u guard reads\n",
         st.gus_during_sb, st.gus_writes_during_sb, st.paced, irqs[7], (unsigned)sc.played, st.guard_reads);
  CHECK(st.ww_during_sb == 0 && ps.ww == 0 && ps.bad_arm == 0 && ps.bad_last == 0 && fs.rule_breaks == 0);
  CHECK(st.gus_writes_during_sb > 1000 && sc.played > 5000 && sc.stalled == 0 && st.stopped == 0 && errors == 0);
  isa8888_destroy(gus); gus = NULL;
  close_all();
}

/* A program's waits by reading the base port: off the bus, but the next access
   comes as late as on ISA. */
static void test_empty(void)
{
  isa8888_pair_stats st;
  isa8888_fdc_sim_stats a, b;
  uint64_t t;
  unsigned i;
  if (open_all()) return;
  (void)isa8888_io_read(gus, 0x240);
  isa8888_pair_get_stats(pair, &st);
  CHECK(st.empty_reads == 0 && !isa8888_pair_sb_runs(pair));
  play();
  CHECK(isa8888_pair_sb_runs(pair));
  gf1(0x09, 0x100);
  isa8888_fdc_sim_get_stats(&ps.gus, &a);
  t = raw.now_us(raw.ctx);
  for (i = 0; i < 400; ++i) (void)isa8888_io_read(gus, 0x240);
  isa8888_fdc_sim_get_stats(&ps.gus, &b);
  CHECK(a.gus_accesses == b.gus_accesses);
  isa8888_io_write(gus, 0x345, 1);
  CHECK(raw.now_us(raw.ctx) - t >= 390);
  isa8888_pair_get_stats(pair, &st);
  CHECK(st.empty_reads == 400 && st.ww_during_sb == 0);
  close_all();
}

/* The same writes with and without the Sound Blaster's DMA leave the same voice
   registers, and a frequency that a voice already has stays off the bus. */
static void test_freq(void)
{
  isa8888_pair_stats st;
  isa8888_fdc_sim_stats a, b;
  uint16_t want[32];
  unsigned i, n = 0, bad = 0;
  if (open_all()) return;
  gf1(0x4C, 0x0700);
  play();
  memset(want, 0, sizeof(want));
  srand(5);
  for (i = 0; i < 3000; ++i) {
    unsigned v = (unsigned)rand() % 32u, k = (unsigned)rand() % 40u;
    isa8888_io_write(gus, 0x342, (uint8_t)v);
    if (k == 0) {                            /* another register between */
      isa8888_io_write(gus, 0x343, 0x07);
      isa8888_io_write(gus, 0x345, (uint8_t)i);
    } else if (k == 1) {                     /* a low byte alone, then another voice */
      isa8888_io_write(gus, 0x343, 0x01);
      isa8888_io_write(gus, 0x344, 0x55);
    } else if (k == 2) {                     /* read it back */
      isa8888_io_write(gus, 0x343, 0x81);
      bad += isa8888_io_read(gus, 0x344) != (uint8_t)want[v];
      bad += isa8888_io_read(gus, 0x345) != (uint8_t)(want[v] >> 8);
      ++n;
    } else {
      want[v] = (uint16_t)(0x400u + (i / 640u) * 0x111u + (k > 37 ? k : 0u));
      gf1(0x01, want[v]);
    }
    if (i % 50 == 0) { isa8888_tick(sb); isa8888_tick(gus); }
  }
  for (i = 0; i < 32; ++i) {
    isa8888_io_write(gus, 0x342, (uint8_t)i);
    isa8888_io_write(gus, 0x343, 0x81);
    bad += isa8888_io_read(gus, 0x344) != (uint8_t)want[i];
    bad += isa8888_io_read(gus, 0x345) != (uint8_t)(want[i] >> 8);
  }
  isa8888_pair_get_stats(pair, &st);
  printf("  frequency: %u of 3000 writes kept off the bus, %u wrong\n", st.same_freq, bad);
  CHECK(bad == 0 && n > 20 && st.same_freq > 1500 && st.ww_during_sb == 0 && ps.ww == 0);
  isa8888_fdc_sim_get_stats(&ps.gus, &a);
  for (i = 0; i < 32; ++i) { isa8888_io_write(gus, 0x342, (uint8_t)i); gf1(0x01, want[i]); }
  isa8888_fdc_sim_get_stats(&ps.gus, &b);
  CHECK(a.gus_accesses == b.gus_accesses);
  gf1(0x4C, 0x0000);                         /* a reset: nothing is known any more */
  gf1(0x4C, 0x0700);
  isa8888_pair_get_stats(pair, &st);
  n = st.same_freq;
  for (i = 0; i < 32; ++i) { isa8888_io_write(gus, 0x342, (uint8_t)i); gf1(0x01, want[i]); }
  isa8888_pair_get_stats(pair, &st);
  CHECK(st.same_freq == n);
  close_all();
}

static void test_stop(void)
{
  isa8888_pair_stats st;
  isa8888_fdc_sim_stats fs;
  uint8_t v;
  if (open_all()) return;
  play();
  slow_us = 25000;                          /* Windows paused the program */
  (void)isa8888_io_read(gus, 0x246);
  CHECK(!isa8888_is_dead(gus) && !isa8888_is_dead(sb));
  seen_slow = 1;
  slow_us = 25000;                          /* the bus was slow */
  (void)isa8888_io_read(gus, 0x246);
  isa8888_pair_get_stats(pair, &st);
  CHECK(isa8888_is_dead(gus) && st.stopped == 1);
  CHECK(sbe.port_read(sbe.ctx, 0x822E, &v) != 0 && sbe.ddma_finish(sbe.ctx, NULL) != 0);
  isa8888_fdc_sim_get_stats(&ps.gus, &fs);
  CHECK(fs.stopped && fs.accesses_after_stop == 0);
  close_all();
  printf("  a slow access on one card stops both; a pause of the PC stops none\n");
}

int main(void)
{
  isa8888_backend none;
  test_both();
  test_empty();
  test_freq();
  test_stop();
  memset(&none, 0, sizeof(none));
  CHECK(isa8888_pair_open(&pair, &none, 0x8240, 0, &sbe, &gbe) == -1 && pair == NULL);
  if (fails) { printf("test_pair: %d FAILED\n", fails); return 1; }
  printf("test_pair: all passed\n");
  return 0;
}
