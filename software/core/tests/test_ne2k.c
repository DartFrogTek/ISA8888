/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_ne2k on a small 8390 model. */
#include <stdio.h>
#include <string.h>
#include "../cards/isa8888_ne2k.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t ram[0x4000], prom[32], reg_cr, isr, mar5, dcr, rcr, tcr;
static unsigned rsar, rbcr, ram_mask;
static int none, stuck_bit, wide_ok, wrote, back_to_back, accesses, fail_at, bad_loop;
static uint64_t clk;

static uint8_t data_r(void)
{
  uint8_t v = rsar < 32 ? prom[rsar] : rsar >= 0x4000 ? ram[(rsar - 0x4000) & ram_mask] : 0xFF;
  rsar++;
  if (rbcr && --rbcr == 0) isr |= 0x40;
  return v;
}
static void data_w(uint8_t v)
{
  if (rsar >= 0x4000) ram[(rsar - 0x4000) & ram_mask] = (uint8_t)(v | (stuck_bit ? 1 : 0));
  rsar++;
  if (rbcr && --rbcr == 0) isr |= 0x40;
}
static int step(int write)
{
  clk += 2;
  if (++accesses == fail_at) return -1;
  if (write && wrote) back_to_back++;
  wrote = write;
  if (dcr && (!(rcr & 0x20) || !(tcr & 2)) && (reg_cr & 0x18)) bad_loop++;
  return 0;
}
static int rd(void *c, uint16_t p, uint8_t *v)
{
  (void)c;
  if (step(0)) return -1;
  p = (uint16_t)(p - 0x8300);
  if (none) { *v = 0xFF; return 0; }
  switch (p) {
  case 0x00: *v = reg_cr; break;
  case 0x07: *v = isr; break;
  case 0x0A: *v = 0x50; break;
  case 0x0B: *v = 0x70; break;
  case 0x0D: *v = (reg_cr & 0x40) ? mar5 : 0; break;
  case 0x10: *v = data_r(); break;
  case 0x1F: *v = 0; isr |= 0x80; break;
  default: *v = 0; break;
  }
  return 0;
}
static int wr(void *c, uint16_t p, uint8_t v)
{
  (void)c;
  if (step(1)) return -1;
  switch (p - 0x8300) {
  /* the start bit stays on after a stop: an RTL8019 that has run reads 23h */
  case 0x00: reg_cr = (uint8_t)(v | (reg_cr & 2)); break;
  case 0x07: isr &= (uint8_t)~v; break;
  case 0x08: rsar = (rsar & 0xFF00u) | v; break;
  case 0x09: rsar = (rsar & 0xFFu) | ((unsigned)v << 8); break;
  case 0x0A: rbcr = (rbcr & 0xFF00u) | v; break;
  case 0x0B: rbcr = (rbcr & 0xFFu) | ((unsigned)v << 8); break;
  case 0x0C: rcr = v; break;
  case 0x0D: if (reg_cr & 0x40) mar5 = v; else tcr = v; break;
  case 0x0E: dcr = v; break;
  case 0x10: data_w(v); break;
  }
  return 0;
}
static int rd16(void *c, uint16_t p, uint16_t *v)
{
  uint8_t a, b;
  (void)c; (void)p;
  if (step(0)) return -1;
  a = data_r(); b = data_r();
  *v = (uint16_t)(a | ((uint16_t)b << 8));
  return 0;
}
static int wr16(void *c, uint16_t p, uint16_t v)
{
  (void)c; (void)p;
  if (step(1)) return -1;
  data_w((uint8_t)v); data_w((uint8_t)(v >> 8));
  return 0;
}
static uint64_t now(void *c) { (void)c; clk += 1; return clk; }

static isa8888_backend B;
static void fresh(void)
{
  static const uint8_t mac[6] = { 0x00, 0x00, 0xB4, 0x12, 0x34, 0x56 };
  int i;
  memset(&B, 0, sizeof B);
  B.port_read = rd; B.port_write = wr; B.now_us = now;
  if (wide_ok) { B.port_read16 = rd16; B.port_write16 = wr16; }
  memset(ram, 0, sizeof ram);
  for (i = 0; i < 32; ++i) prom[i] = 0x42;
  for (i = 0; i < 12; ++i) prom[i] = mac[i / 2];
  reg_cr = 0x21; isr = 0; mar5 = 0x3C; dcr = rcr = tcr = 0;
  rsar = rbcr = 0; ram_mask = 0x1FFF;
  none = stuck_bit = wrote = back_to_back = accesses = fail_at = bad_loop = 0;
}

int main(void)
{
  isa8888_ne2k n;
  int total, i;
  for (wide_ok = 0; wide_ok < 2; ++wide_ok) {
    fresh();
    CHECK(isa8888_ne2k_probe(&B, 0x8300, &n) == 0);
    CHECK(n.reset_ok && n.doubled && n.slot8 && n.mac[2] == 0xB4 && n.mac[5] == 0x56 && mar5 == 0x3C);
    CHECK(isa8888_ne2k_ram_test(&B, 0x8300, &n) == 0 && n.words == 96 && n.words_bad == 0);
    CHECK(back_to_back == 0 && !wrote && bad_loop == 0 && (reg_cr & 0xFD) == 0x21);
    total = accesses;
    for (i = 0; i < 130; ++i) CHECK(isa8888_ne2k_ram_turn(&B, 0x8300, &n, (uint32_t)i) == 0);
    CHECK(n.words == 96 + 130 * 16 && n.words_bad == 0 && back_to_back == 0 && !wrote);
    CHECK(reg_cr == 0x23 && isa8888_ne2k_probe(&B, 0x8300, &n) == 0);   /* a second time in one boot */
    stuck_bit = 1;
    CHECK(isa8888_ne2k_ram_turn(&B, 0x8300, &n, 5) == 1);
    CHECK(isa8888_ne2k_ram_test(&B, 0x8300, &n) == 1 && n.words_bad > 0);
    /* a real NE2000 has 16 KB: signature WW, word mode */
    fresh();
    for (i = 12; i < 32; ++i) prom[i] = 0x57;
    ram_mask = 0x3FFF;
    CHECK(isa8888_ne2k_probe(&B, 0x8300, &n) == 0 && !n.slot8);
    CHECK(isa8888_ne2k_ram_test(&B, 0x8300, &n) == 0 && dcr == 0x49);
    ram_mask = 0x1FFF;   /* 8 KB that answers twice: seen */
    CHECK(isa8888_ne2k_ram_test(&B, 0x8300, &n) == 1);
    /* nothing there: one read */
    fresh();
    none = 1;
    CHECK(isa8888_ne2k_probe(&B, 0x8300, &n) == 1 && accesses == 1);
    /* an access that fails ends it, wherever it is */
    for (i = 1; i <= total; ++i) {
      int k;
      fresh();
      fail_at = i;
      k = isa8888_ne2k_probe(&B, 0x8300, &n);
      if (k == 0) k = isa8888_ne2k_ram_test(&B, 0x8300, &n);
      CHECK(k == -1 && accesses == i);
      if (fails) break;
    }
  }
  printf("ne2k: %s\n", fails ? "FAILED" : "all passed");
  return fails != 0;
}
