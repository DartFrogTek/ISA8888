/* SPDX-License-Identifier: MIT */
/* An NE2000's PROM and buffer RAM: see isa8888_ne2k.h. */
#include "isa8888_ne2k.h"
#include <string.h>

#define NE_CR    0x00u
#define NE_ISR   0x07u
#define NE_RSAR0 0x08u
#define NE_RSAR1 0x09u
#define NE_RBCR0 0x0Au
#define NE_RBCR1 0x0Bu
#define NE_RCR   0x0Cu
#define NE_TCR   0x0Du   /* page 0 write; read: CNTR0; page 1: MAR5 */
#define NE_DCR   0x0Eu
#define NE_IMR   0x0Fu
#define NE_DATA  0x10u
#define NE_RESET 0x1Fu

typedef struct ne_io {
  const isa8888_backend *be;
  uint16_t base;
  int wrote;             /* the last access was a write */
} ne_io;

static int ne_r(ne_io *c, unsigned reg, uint8_t *v)
{
  c->wrote = 0;
  return c->be->port_read(c->be->ctx, (uint16_t)(c->base + reg), v) != 0 ? -1 : 0;
}

static int ne_gap(ne_io *c)
{
  uint8_t v;
  return c->wrote ? ne_r(c, NE_ISR, &v) : 0;
}

static int ne_w(ne_io *c, unsigned reg, unsigned v)
{
  if (ne_gap(c) != 0)
    return -1;
  c->wrote = 1;
  return c->be->port_write(c->be->ctx, (uint16_t)(c->base + reg), (uint8_t)v) != 0 ? -1 : 0;
}

/* a list of register, value pairs */
static int ne_list(ne_io *c, const uint8_t *rv, unsigned pairs)
{
  while (pairs--) {
    if (ne_w(c, rv[0], rv[1]) != 0)
      return -1;
    rv += 2;
  }
  return 0;
}

/* wait for ISR bits; 0 = there, 1 = timeout, -1 = access failed */
static int ne_wait(ne_io *c, uint8_t bits, uint32_t ms)
{
  uint64_t t0 = c->be->now_us(c->be->ctx);
  uint8_t v;
  do {
    if (ne_r(c, NE_ISR, &v) != 0)
      return -1;
    if (v & bits)
      return 0;
  } while (c->be->now_us(c->be->ctx) - t0 < (uint64_t)ms * 1000u);
  return 1;
}

static int ne_word_w(ne_io *c, uint16_t v)
{
  if (!c->be->port_write16)
    return ne_w(c, NE_DATA, v & 0xFFu) != 0 || ne_w(c, NE_DATA, v >> 8) != 0 ? -1 : 0;
  if (ne_gap(c) != 0)
    return -1;
  c->wrote = 1;
  return c->be->port_write16(c->be->ctx, (uint16_t)(c->base + NE_DATA), v) != 0 ? -1 : 0;
}

static int ne_word_r(ne_io *c, uint16_t *v)
{
  uint8_t a, b;
  if (c->be->port_read16) {
    c->wrote = 0;
    return c->be->port_read16(c->be->ctx, (uint16_t)(c->base + NE_DATA), v) != 0 ? -1 : 0;
  }
  if (ne_r(c, NE_DATA, &a) != 0 || ne_r(c, NE_DATA, &b) != 0)
    return -1;
  *v = (uint16_t)(a | ((uint16_t)b << 8));
  return 0;
}

int isa8888_ne2k_probe(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n)
{
  static const uint8_t prom_read[] = {
    NE_CR, 0x21, NE_DCR, 0x48, NE_RBCR0, 0, NE_RBCR1, 0, NE_IMR, 0, NE_ISR, 0xFF,
    NE_RCR, 0x20,          /* monitor: receive nothing */
    NE_TCR, 0x02,          /* internal loopback: send nothing */
    NE_RBCR0, 32, NE_RBCR1, 0, NE_RSAR0, 0, NE_RSAR1, 0, NE_CR, 0x0A
  };
  ne_io c;
  uint8_t v, mar5;
  unsigned i;
  int k, same = 1;

  memset(n, 0, sizeof(*n));
  c.be = be;
  c.base = base;
  c.wrote = 0;
  if (ne_r(&c, NE_CR, &n->cr) != 0) return -1;
  if (n->cr == 0xFF) return 1;
  if (ne_r(&c, 0x0A, &n->id0) != 0 || ne_r(&c, 0x0B, &n->id1) != 0) return -1;

  /* Linux ne.c: page 1 register 0Dh takes a value, page 0 0Dh (a counter) reads 0 */
  if (ne_w(&c, NE_CR, 0x61) != 0 || ne_r(&c, NE_TCR, &mar5) != 0 || ne_w(&c, NE_TCR, 0xFF) != 0 ||
      ne_w(&c, NE_CR, 0x21) != 0 || ne_r(&c, NE_TCR, &v) != 0 ||
      ne_w(&c, NE_CR, 0x61) != 0 || ne_w(&c, NE_TCR, mar5) != 0 || ne_w(&c, NE_CR, 0x21) != 0 ||
      ne_r(&c, NE_CR, &v) != 0)
    return -1;
  /* bit 1 (start) stays on in a chip that has run: 23h, seen on an RTL8019 */
  if ((v & 0xFDu) != 0x21) return 1;

  if (ne_r(&c, NE_RESET, &v) != 0 || ne_w(&c, NE_RESET, v) != 0) return -1;
  k = ne_wait(&c, 0x80, 500);
  if (k < 0) return -1;
  n->reset_ok = k == 0;
  if (ne_w(&c, NE_ISR, 0xFF) != 0) return -1;

  if (ne_list(&c, prom_read, sizeof(prom_read) / 2u) != 0) return -1;
  for (i = 0; i < 32; ++i)
    if (ne_r(&c, NE_DATA, &n->prom[i]) != 0) return -1;
  if (ne_w(&c, NE_CR, 0x21) != 0 || ne_r(&c, NE_ISR, &v) != 0) return -1;

  n->doubled = 1;
  for (i = 0; i < 32; i += 2)
    if (n->prom[i] != n->prom[i + 1]) n->doubled = 0;
  for (i = 1; i < 32; ++i)
    if (n->prom[i] != n->prom[0]) same = 0;
  for (i = 0; i < 6; ++i)
    n->mac[i] = n->prom[n->doubled ? 2 * i : i];
  n->sig[0] = n->prom[n->doubled ? 28 : 14];
  n->sig[1] = n->prom[n->doubled ? 30 : 15];
  /* an RTL8019 in an 8-bit slot takes byte transfers only */
  n->slot8 = n->id0 == 0x50 && n->id1 == 0x70 && n->sig[0] == 0x42 && n->sig[1] == 0x42;
  return same ? 1 : 0;
}

static int ne_remote(ne_io *c, uint16_t addr, unsigned bytes, unsigned cmd)
{
  return ne_w(c, NE_CR, 0x22) != 0 || ne_w(c, NE_ISR, 0x40) != 0 ||
         ne_w(c, NE_RBCR0, bytes & 0xFFu) != 0 || ne_w(c, NE_RBCR1, bytes >> 8) != 0 ||
         ne_w(c, NE_RSAR0, addr & 0xFFu) != 0 || ne_w(c, NE_RSAR1, addr >> 8) != 0 ||
         ne_w(c, NE_CR, cmd) != 0 ? -1 : 0;
}

#define NE_WORDS 16u

int isa8888_ne2k_ram_test(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n)
{
  static const uint16_t at[2][3] = { { 0x4000, 0x6000, 0x7FE0 }, { 0x4000, 0x5000, 0x5FE0 } };
  static const uint16_t pat[2] = { 0xA55A, 0x5AA5 };
  const uint16_t *a = at[n->slot8 ? 1 : 0];
  ne_io c;
  uint16_t w;
  uint8_t v;
  unsigned p, b, i;
  int k, bad = 0;

  c.be = be;
  c.base = base;
  c.wrote = 0;
  n->words = n->words_bad = 0;
  if (ne_w(&c, NE_CR, 0x21) != 0 || ne_w(&c, NE_DCR, n->slot8 ? 0x48 : 0x49) != 0 ||
      ne_w(&c, NE_RCR, 0x20) != 0 || ne_w(&c, NE_TCR, 0x02) != 0)
    return -1;
  for (p = 0; p < 2; ++p) {
    for (b = 0; b < 3; ++b) {
      if (ne_remote(&c, a[b], NE_WORDS * 2u, 0x12) != 0) return -1;
      for (i = 0; i < NE_WORDS; ++i)
        if (ne_word_w(&c, (uint16_t)((a[b] + 2u * i) ^ pat[p])) != 0) return -1;
      k = ne_wait(&c, 0x40, 200);
      if (k < 0) return -1;
      bad |= k;
    }
    for (b = 0; b < 3; ++b) {
      if (ne_remote(&c, a[b], NE_WORDS * 2u, 0x0A) != 0) return -1;
      for (i = 0; i < NE_WORDS; ++i) {
        if (ne_word_r(&c, &w) != 0) return -1;
        n->words++;
        if (w != (uint16_t)((a[b] + 2u * i) ^ pat[p])) n->words_bad++;
      }
      k = ne_wait(&c, 0x40, 200);
      if (k < 0) return -1;
      bad |= k;
    }
  }
  if (ne_w(&c, NE_CR, 0x21) != 0 || ne_r(&c, NE_ISR, &v) != 0) return -1;
  return bad || n->words_bad ? 1 : 0;
}

int isa8888_ne2k_ram_turn(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n, uint32_t seq)
{
  uint16_t at = (uint16_t)(0x4000u + (seq & 63u) * 64u), w;
  ne_io c;
  uint8_t v;
  unsigned i, bad = 0;
  int k;

  c.be = be;
  c.base = base;
  c.wrote = 0;
  if (ne_remote(&c, at, NE_WORDS * 2u, 0x12) != 0) return -1;
  for (i = 0; i < NE_WORDS; ++i)
    if (ne_word_w(&c, (uint16_t)(seq * 2503u + i * 4099u)) != 0) return -1;
  k = ne_wait(&c, 0x40, 5);
  if (k < 0) return -1;
  bad += (unsigned)k;
  if (ne_remote(&c, at, NE_WORDS * 2u, 0x0A) != 0) return -1;
  for (i = 0; i < NE_WORDS; ++i) {
    if (ne_word_r(&c, &w) != 0) return -1;
    n->words++;
    if (w != (uint16_t)(seq * 2503u + i * 4099u)) {
      n->words_bad++;
      bad++;
    }
  }
  k = ne_wait(&c, 0x40, 5);
  if (k < 0) return -1;
  bad += (unsigned)k;
  if (ne_w(&c, NE_CR, 0x21) != 0 || ne_r(&c, NE_ISR, &v) != 0) return -1;
  return bad ? 1 : 0;
}
