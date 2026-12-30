/* SPDX-License-Identifier: MIT */
/* isa8888_find.c on made-up cards, alone and together. */
#include "../cards/isa8888_find.h"
#include "../include/isa8888/setup.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++bad; } } while (0)

enum { C_FDC = 1, C_GUS = 2, C_PGUS = 4, C_NE2K = 8, C_PMEM = 16, C_VGA = 32, C_VGA_OFF = 64, C_CGA = 128, C_HGC = 256,
       C_SB = 512, C_MEM = 1024, C_PGFX = 2048 };
typedef struct bus {
  unsigned cards;
  uint8_t mix_dma, mix_irq, mix_i;
  int mix_ro, mix_writes, b2b;
  uint8_t mode, pg_reg, pg_n, pm, seq, crtc[2], cur[2], dsp_n, dsp_q[4];
  int pg_asked, woken, last_write, die_after, dsp_reset;
  uint16_t alias;
  uint64_t us;
} bus;
static uint8_t sb_mix = 0x02;   /* mixer 81h of the next Sound Blaster */
static uint8_t sb_mix_irq = 0xF2;   /* and 80h */
static int sb_config;           /* run isa8888_sb16_config too */
static uint8_t dsp_major = 4;
static int sb_mix_ro;           /* it takes no write to them */
static int open_what = ISA8888_OPEN_PGUS | ISA8888_OPEN_VGA;   /* by the setup */
static const char fw[] = "picogus-multi v4";

/* inside a window of the setup? */
static int open_port(const bus *b, uint16_t hp)
{
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  int i, n = isa8888_setup_windows(b->alias, (open_what & ISA8888_OPEN_VGA ? ISA8888_SETUP_ALT_VGA : 0) | (open_what & ISA8888_OPEN_NO_280 ? ISA8888_SETUP_ALT_DISKS : 0), w);
  for (i = 0; i < n; ++i)
    if (hp >= w[i].base && hp < w[i].base + (1u << w[i].size_log2)) return 1;
  return 0;
}

static int sb_waits;            /* a byte waits at power-on, and unused bits read as ones */
static int rd(void *c, uint16_t hp, uint8_t *v)
{
  bus *b = (bus *)c;
  uint16_t p = (uint16_t)(hp & 0x3FF);
  int vga = (b->cards & C_VGA) || ((b->cards & C_VGA_OFF) && b->woken == 7);
  if (b->die_after >= 0 && b->die_after-- == 0) return -1;
  CHECK((hp & 0xF000) == b->alias);
  CHECK(open_port(b, hp));
  b->last_write = 0;
  *v = 0xFF;
  if (p == 0x3F4 && (b->cards & C_FDC)) *v = 0x80;
  if (p == 0x246 && (b->cards & C_GUS)) *v = 0;
  if (p == 0x300 && (b->cards & C_NE2K)) *v = 0x21;
  if (p == 0x2A3 && (b->cards & C_PMEM)) *v = b->pm++;
  if (p == 0x2A0 && (b->cards & C_PGFX)) *v = 0xD2;
  if (p == 0x2A5 && (b->cards & C_PGFX)) *v = 1;
  if (p == 0x1D2) ++b->pg_asked;
  if (p == 0x1D2 && (b->cards & C_PGUS)) {
    if (b->pg_reg == 1) *v = 3;
    else if (b->pg_reg == 2) *v = (uint8_t)(b->pg_n < sizeof(fw) ? fw[b->pg_n++] : 0);
    else if (b->pg_reg == 3) *v = b->mode;
  }
  if (b->cards & C_SB) {
    if (p == 0x22E) *v = b->dsp_n ? 0xAA : 0x2A;
    if (p == 0x22C) *v = 0x2A;
    if (sb_waits && (p == 0x22E || p == 0x22C)) *v = b->dsp_n ? 0xFF : 0x7F;
    if (p == 0x224) *v = b->mix_i;
    if (p == 0x225 && b->mix_i == 0x80) *v = b->mix_irq;
    if (p == 0x225 && b->mix_i == 0x81) *v = b->mix_dma;
    if (p == 0x22A) { *v = b->dsp_q[0]; memmove(b->dsp_q, b->dsp_q + 1, 3); if (b->dsp_n) --b->dsp_n; }
  }
  if (vga && p == 0x3CC) *v = 0x67;
  if (vga && p == 0x3C4) *v = b->seq;
  if (p == 0x3D5 && (vga || (b->cards & C_CGA)) && b->crtc[0] == 15) *v = b->cur[0];
  if (p == 0x3B5 && (b->cards & C_HGC) && b->crtc[1] == 15) *v = b->cur[1];
  return 0;
}
static int wr(void *c, uint16_t hp, uint8_t v)
{
  bus *b = (bus *)c;
  uint16_t p = (uint16_t)(hp & 0x3FF);
  if (b->die_after >= 0 && b->die_after-- == 0) return -1;
  CHECK(open_port(b, hp));
  CHECK(p < 0x2A0 || p > 0x2AF);
  if (b->last_write && p >= 0x224 && p <= 0x225) ++b->b2b;
  b->last_write = 1;
  if (p == 0x1D0) { b->pg_reg = v; b->pg_n = 0; }
  if (p == 0x3C4) b->seq = v;
  if (p == 0x3D4) b->crtc[0] = v;
  if (p == 0x3D5) b->cur[0] = v;
  if (p == 0x3B4) b->crtc[1] = v;
  if (p == 0x3B5) b->cur[1] = v;
  if ((hp & 0xFFF) == 0x6E8 && v == 0x0E) b->woken |= 1;
  if (p == 0x102 && (v & 1)) b->woken |= 2;
  if (p == 0x3C3 && (v & 1)) b->woken |= 4;
  if (p == 0x224) b->mix_i = v;
  if (p == 0x225) {
    ++b->mix_writes;
    if (!b->mix_ro && b->mix_i == 0x80) b->mix_irq = (uint8_t)(v | 0xF0u);
    if (!b->mix_ro && b->mix_i == 0x81) b->mix_dma = v;
  }
  if (p == 0x226) { if (!v && b->dsp_reset) { b->dsp_n = 1; b->dsp_q[0] = 0xAA; } b->dsp_reset = v; }
  if (p == 0x22C && v == 0xE1) { b->dsp_n = 2; b->dsp_q[0] = dsp_major; b->dsp_q[1] = 5; }
  return 0;
}
static int mr(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  bus *b = (bus *)c;
  uint32_t i;
  (void)w;
  if (b->die_after >= 0 && b->die_after-- == 0) return -1;
  for (i = 0; i < n; ++i, ++a)
    d[i] = (b->cards & (C_VGA | C_VGA_OFF)) && a >= 0xC0000 && a < 0xC1000
             ? (uint8_t)(a == 0xC0000 ? 0x55 : a == 0xC0001 ? 0xAA : a == 0xC0002 ? 8 : a == 0xC0FFF ? 0xF9 : 0) : 0xFF;
  return 0;
}
static uint64_t now(void *c) { return ((bus *)c)->us++; }

static int run(bus *b, unsigned cards, uint8_t mode, uint16_t alias, isa8888_found *f, int die)
{
  isa8888_backend be;
  int i;
  memset(&be, 0, sizeof(be));
  memset(b, 0, sizeof(*b));
  b->mix_dma = sb_mix; b->mix_irq = sb_mix_irq; b->mix_ro = sb_mix_ro;
  b->cards = cards; b->mode = mode; b->alias = alias; b->die_after = die;
  b->cur[0] = 0x33; b->cur[1] = 0x44;
  be.ctx = b; be.port_read = rd; be.port_write = wr; be.now_us = now;
  if (cards & C_MEM) be.mem_read = mr;
  if (sb_waits) { b->dsp_n = 1; b->dsp_q[0] = 0xAA; }
  i = isa8888_find_cards(&be, alias, open_what, f);
  if (i || !sb_config) return i;
  b->mix_writes = b->b2b = 0;
  return isa8888_sb16_config(&be, alias, f);
}

static void test_sb16_config(void)
{
  bus b;
  isa8888_found f;
  int i, j, n;
  sb_config = 1;
  for (i = 0; i < 256; ++i)
    for (j = 0; j < 16; ++j) {
      int irq = j == 1 ? 2 : j == 2 ? 5 : j == 4 ? 7 : j == 8 ? 10 : 0;
      int dma = (i & 0x0B) == 2 ? 1 : (i & 0x0B) == 8 ? 3 : 0;
      int ok = irq && dma && !(i & 0xE0);
      if (i == 0xFF && j == 15) continue;
      sb_mix = (uint8_t)i; sb_mix_irq = (uint8_t)(0xF0 | j); sb_mix_ro = 0;
      CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && b.b2b == 0 && !b.last_write);
      CHECK(f.sb_irq == (irq ? irq : 5) && f.sb_dma == (dma ? dma : 1));
      CHECK(f.sb_cfg == (ok ? ISA8888_SB_CFG_KEPT : ISA8888_SB_CFG_SET) && (ok ? b.mix_writes == 0 : b.mix_writes > 0));
      CHECK(!(b.mix_dma & 0xE0) && isa8888_found_channels(&f, 0x0A) == (dma == 3 ? 0x08 : 0x02));
      sb_mix_ro = 1;
      CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && b.mix_dma == i && f.sb_irq == irq && f.sb_dma == dma);
      CHECK(f.sb_cfg == (ok ? ISA8888_SB_CFG_KEPT : ISA8888_SB_CFG_FIXED));
    }
  /* next to a GUS (IRQ 5, DMA 1) */
  for (i = 0; i < 256; ++i)
    for (j = 0; j < 16; ++j) {
      int irq = j == 1 ? 2 : j == 4 ? 7 : j == 8 ? 10 : 0;
      int dma = (i & 0x0B) == 8 ? 3 : 0;
      int ok = irq && dma && !(i & 0xE0);
      if (i == 0xFF && j == 15) continue;
      sb_mix = (uint8_t)i; sb_mix_irq = (uint8_t)(0xF0 | j); sb_mix_ro = 0;
      CHECK(run(&b, C_SB | C_GUS | C_FDC, 0, 0x8000, &f, -1) == 0 && b.b2b == 0 && !b.last_write && f.gus);
      CHECK(f.sb_irq == (irq ? irq : 7) && f.sb_dma == 3 && !(b.mix_dma & 0xE0));
      CHECK(f.sb_cfg == (ok ? ISA8888_SB_CFG_KEPT : ISA8888_SB_CFG_SET) && (ok ? b.mix_writes == 0 : b.mix_writes > 0));
      CHECK(isa8888_found_channels(&f, 0x0A) == 0x0E && isa8888_found_channels(&f, 0x08) == 0x0E);
      sb_mix_ro = 1;
      CHECK(run(&b, C_SB | C_GUS, 0, 0x8000, &f, -1) == 0 && b.mix_dma == i);
      CHECK(f.sb_cfg == (ok ? ISA8888_SB_CFG_KEPT : ISA8888_SB_CFG_FIXED));
    }
  sb_mix_ro = 0;
  sb_mix = 0xFF; sb_mix_irq = 0xFF;                       /* no mixer there */
  CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb_cfg == ISA8888_SB_CFG_NONE && !b.mix_writes);
  sb_mix = 0; sb_mix_irq = 0xF0;
  CHECK(run(&b, C_FDC | C_GUS, 0, 0x8000, &f, -1) == 0 && f.sb_cfg == ISA8888_SB_CFG_NONE && !b.last_write);
  dsp_major = 3;                                          /* an SB Pro has other registers there */
  CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb && f.sb_cfg == ISA8888_SB_CFG_NONE && !b.mix_writes);
  dsp_major = 4;
  for (n = 0; run(&b, C_SB, 0, 0x8000, &f, n) != 0; ++n) CHECK(b.die_after == -1);
  CHECK(n > 20);
  sb_config = 0;
  sb_mix = 0x02; sb_mix_irq = 0xF2;
}

int main(void)
{
  bus b;
  isa8888_found f;
  int i, n;
  CHECK(run(&b, 0, 0, 0x8000, &f, -1) == 0);
  CHECK(!f.fdc && !f.gus && !f.sb && !f.pgus && !f.ne2k && !f.picomem && !f.video && f.n_areas == 0 && !b.last_write);
  /* this PC's three cards, on the second card's ports too */
  for (i = 0; i < 2; ++i) {
    CHECK(run(&b, C_FDC | C_GUS | C_PGUS | C_NE2K, 1, i ? 0x9000 : 0x8000, &f, -1) == 0);
    CHECK(f.fdc && f.fdc_msr == 0x80 && f.gus && f.pgus && f.pgus_mode == 1 && !strcmp(f.pgus_fw, fw) && f.ne2k_cr == 0x21);
    CHECK(!f.sb && !f.picomem && !f.video && !b.last_write);
  }
  /* a PicoGFX next to all three: each is found, the DMA channels stay theirs */
  CHECK(run(&b, C_FDC | C_GUS | C_PGUS | C_NE2K | C_PGFX, 1, 0x8000, &f, -1) == 0);
  CHECK(f.fdc && f.gus && f.pgus && f.pgus_mode == 1 && !strcmp(f.pgus_fw, fw) && f.ne2k && f.pgfx && f.pgfx_ver == 1);
  CHECK(!f.sb && !f.picomem && !f.video && !b.last_write && isa8888_found_channels(&f, 0x0A) == 0x06);
  CHECK(run(&b, C_PGFX, 0, 0x8000, &f, -1) == 0 && f.pgfx && !f.pgus && !f.gus && isa8888_found_channels(&f, 0x0A) == 0);
  CHECK(run(&b, C_PMEM, 0, 0x8000, &f, -1) == 0 && f.picomem && !f.pgfx);
  /* a PicoGUS in Sound Blaster mode answers as a DSP too, and says its channel */
  CHECK(run(&b, C_PGUS | C_SB, 5, 0x8000, &f, -1) == 0 && f.pgus && f.sb && !f.gus && f.sb_major == 4 && f.sb_dma == 1);
  /* its saved mode is not what it plays until the next power-on */
  CHECK(run(&b, C_PGUS | C_GUS, 5, 0x8000, &f, -1) == 0 && f.pgus && f.gus && !f.sb && f.pgus_mode == 5);
  CHECK(isa8888_pgus_mode_now("picogus-gus v4.1.1", 5) == 1 && isa8888_pgus_mode_now("picogus-sb-dbopl3 v4.1.1", 1) == 5);
  CHECK(isa8888_pgus_mode_now("picogus-usb v4.1.1", 1) == 6 && isa8888_pgus_mode_now("picogus-psg v4.2.0", 1) == 4 && isa8888_pgus_mode_now("picogus-mpu401 v4.1.1", 1) == 3 && isa8888_pgus_mode_now("picogus-adlib-dbopl3 v4.1.1", 1) == 2);
  CHECK(isa8888_pgus_mode_now(fw, 7) == 7);
  /* next to a VGA that is off: both are found in one boot */
  CHECK(run(&b, C_PGUS | C_GUS | C_VGA_OFF, 1, 0x8000, &f, -1) == 0 && f.pgus && f.gus && f.video_woken);
  /* a boot set up without the control port: it is not asked */
  /* `setup disks`: nothing at 280h-2FFh is asked, the rest is found */
  open_what = ISA8888_OPEN_PGUS | ISA8888_OPEN_NO_280;
  CHECK(run(&b, C_FDC | C_PGUS | C_GUS | C_NE2K | C_PGFX | C_PMEM, 1, 0x8000, &f, -1) == 0);
  CHECK(f.fdc && f.gus && f.pgus && f.ne2k && !f.pgfx && !f.picomem && !f.video);
  open_what = ISA8888_OPEN_VGA;
  CHECK(run(&b, C_PGUS | C_GUS, 1, 0x8000, &f, -1) == 0 && f.gus && !f.pgus && !b.pg_asked);
  open_what = ISA8888_OPEN_PGUS | ISA8888_OPEN_VGA;
  CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb && f.sb_major == 4 && f.sb_minor == 5 && !f.pgus);
  CHECK(run(&b, C_PMEM | C_VGA | C_MEM, 0, 0x8000, &f, -1) == 0 && f.picomem && f.video == ISA8888_VIDEO_VGA);
  CHECK(!f.video_woken && f.video_bios && b.woken == 0 && f.n_areas == 3 && b.cur[0] == 0x33);
  CHECK(run(&b, C_VGA_OFF, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_VGA && f.video_woken && !b.last_write);
  CHECK(run(&b, C_CGA, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_COLOR && b.cur[0] == 0x33 && !b.woken);
  CHECK(run(&b, C_HGC, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_MONO && b.cur[1] == 0x44 && !b.woken);
  /* any access failing ends it: nothing after it */
  for (n = 0; run(&b, 0x7FF, 0, 0x8000, &f, n) != 0; ++n) CHECK(b.die_after == -1);
  CHECK(n > 60);
  /* the DMA channels of the cards that answer */
  CHECK(run(&b, 0, 0, 0x8000, &f, -1) == 0 && isa8888_found_channels(&f, 0x0A) == 0);
  CHECK(run(&b, C_NE2K | C_CGA, 0, 0x8000, &f, -1) == 0 && isa8888_found_channels(&f, 0xEF) == 0);
  CHECK(run(&b, C_FDC, 0, 0x8000, &f, -1) == 0 && isa8888_found_channels(&f, 0x0A) == 0x04);
  CHECK(run(&b, C_FDC | C_GUS | C_NE2K, 0, 0x8000, &f, -1) == 0);
  CHECK(isa8888_found_channels(&f, 0x0A) == 0x06 && isa8888_found_channels(&f, 0) == 0x06 && isa8888_found_channels(&f, 0x0E) == 0x06);
  CHECK(isa8888_found_channels(&f, 0x08) == 0x0C && isa8888_found_channels(&f, 0x0C) == 0x0C);
  /* an SB16 says it itself, whatever was allowed; anything else than 1 or 3 is not taken */
  for (i = 0; i < 256; ++i) {
    int want = i == 0xFF ? 0 : (i & 0x0B) == 2 ? 1 : (i & 0x0B) == 8 ? 3 : 0;
    sb_mix = (uint8_t)i;
    CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb_dma == want && !b.last_write);
    CHECK(isa8888_found_channels(&f, 0x0A) == (want == 3 ? 0x08 : 0x02));
    CHECK(isa8888_found_channels(&f, 0x08) == (want == 1 ? 0x02 : 0x08));
  }
  sb_mix = 0x02;
  test_sb16_config();
  sb_waits = 1;
  CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb && f.sb_major == 4);
  CHECK(run(&b, 0, 0, 0x8000, &f, -1) == 0 && !f.sb);
  sb_waits = 0;

  printf("test_find: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
