/* SPDX-License-Identifier: MIT */
/* isa8888_find.c on made-up cards, alone and together. */
#include "../cards/isa8888_find.h"
#include "../include/isa8888/setup.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++bad; } } while (0)

enum { C_FDC = 1, C_GUS = 2, C_PGUS = 4, C_NE2K = 8, C_PMEM = 16, C_VGA = 32, C_VGA_OFF = 64, C_CGA = 128, C_HGC = 256,
       C_SB = 512, C_MEM = 1024 };
typedef struct bus {
  unsigned cards;
  uint8_t mode, pg_reg, pg_n, pm, seq, crtc[2], cur[2], dsp_n, dsp_q[4];
  int woken, last_write, die_after, dsp_reset;
  uint16_t alias;
  uint64_t us;
} bus;
static const char fw[] = "picogus-multi v4";

/* inside a window of the setup? */
static int open_port(const bus *b, uint16_t hp)
{
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  int i, n = isa8888_setup_windows(b->alias, (b->cards & C_PGUS) ? ISA8888_SETUP_PGUS : ISA8888_SETUP_VGA, w);
  for (i = 0; i < n; ++i)
    if (hp >= w[i].base && hp < w[i].base + (1u << w[i].size_log2)) return 1;
  return 0;
}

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
  if (p == 0x1D2 && (b->cards & C_PGUS)) {
    if (b->pg_reg == 1) *v = 3;
    else if (b->pg_reg == 2) *v = (uint8_t)(b->pg_n < sizeof(fw) ? fw[b->pg_n++] : 0);
    else if (b->pg_reg == 3) *v = b->mode;
  }
  if (b->cards & C_SB) {
    if (p == 0x22E) *v = b->dsp_n ? 0xAA : 0x2A;
    if (p == 0x22C) *v = 0x2A;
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
  if (p == 0x226) { if (!v && b->dsp_reset) { b->dsp_n = 1; b->dsp_q[0] = 0xAA; } b->dsp_reset = v; }
  if (p == 0x22C && v == 0xE1) { b->dsp_n = 2; b->dsp_q[0] = 4; b->dsp_q[1] = 5; }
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
  memset(&be, 0, sizeof(be));
  memset(b, 0, sizeof(*b));
  b->cards = cards; b->mode = mode; b->alias = alias; b->die_after = die;
  b->cur[0] = 0x33; b->cur[1] = 0x44;
  be.ctx = b; be.port_read = rd; be.port_write = wr; be.now_us = now;
  if (cards & C_MEM) be.mem_read = mr;
  return isa8888_find_cards(&be, alias, (cards & C_PGUS) ? ISA8888_SETUP_PGUS : ISA8888_SETUP_VGA, f);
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
  CHECK(run(&b, C_PGUS, 5, 0x8000, &f, -1) == 0 && f.sb && !f.gus && f.sb_major == 0);
  CHECK(run(&b, C_SB, 0, 0x8000, &f, -1) == 0 && f.sb && f.sb_major == 4 && f.sb_minor == 5 && !f.pgus);
  CHECK(run(&b, C_PMEM | C_VGA | C_MEM, 0, 0x8000, &f, -1) == 0 && f.picomem && f.video == ISA8888_VIDEO_VGA);
  CHECK(!f.video_woken && f.video_bios && b.woken == 0 && f.n_areas == 3 && b.cur[0] == 0x33);
  CHECK(run(&b, C_VGA_OFF, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_VGA && f.video_woken && !b.last_write);
  CHECK(run(&b, C_CGA, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_COLOR && b.cur[0] == 0x33 && !b.woken);
  CHECK(run(&b, C_HGC, 0, 0x8000, &f, -1) == 0 && f.video == ISA8888_VIDEO_MONO && b.cur[1] == 0x44 && !b.woken);
  /* any access failing ends it: nothing after it */
  for (n = 0; run(&b, 0x7FF & ~C_PGUS, 0, 0x8000, &f, n) != 0; ++n) CHECK(b.die_after == -1);
  CHECK(n > 60);
  printf("test_find: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
