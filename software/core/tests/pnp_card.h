/* SPDX-License-Identifier: MIT */
/* Made-up ISA Plug and Play cards for tests: the protocol side as a card has it
   (key, isolation with several cards on one bus, description, registers).  The
   sound or modem behind it is the test's: pnp_at says which port a host port
   hits.  Plain data, so a caller can keep a pnp_bus in a file. */
#ifndef PNP_CARD_H
#define PNP_CARD_H
#include <stdint.h>
#include <string.h>

enum { PNP_WAIT_KEY = 0, PNP_SLEEP, PNP_ISOLATION, PNP_CONFIG };
typedef struct pnp_card {
  uint8_t text[512];        /* 9 bytes identifier, then the description */
  int len, parts;
  int all16;                /* the parts look at 16 address bits */
  int keep10;               /* the base registers keep only bits 9:0 */
  int stuck;                /* registers do not take a write */
  int state, key, csn, bit, half, driving, out, pos, part;
  uint8_t reg[4][256];
} pnp_card;
typedef struct pnp_bus {
  int n;
  uint8_t addr, lfsr;
  uint16_t rdp;
  uint16_t busy_port;       /* something else answers at this ISA port (0 = none) */
  uint32_t reads, writes, activations;
  pnp_card c[4];
} pnp_bus;

static void pnp_byte(pnp_card *c, int v) { c->text[c->len++] = (uint8_t)v; }
static void pnp_id3(pnp_card *c, const char *id)   /* "CTL0070" */
{
  int i, x = 0;
  unsigned v = (unsigned)(id[0] - '@') << 10 | (unsigned)(id[1] - '@') << 5 | (unsigned)(id[2] - '@');
  for (i = 3; i < 7; ++i) x = x << 4 | (id[i] >= 'A' ? id[i] - 'A' + 10 : id[i] - '0');
  pnp_byte(c, (int)(v >> 8)); pnp_byte(c, (int)(v & 255)); pnp_byte(c, x >> 8); pnp_byte(c, x & 255);
}
static void pnp_begin(pnp_card *c, const char *id, uint32_t serial, const char *name)
{
  uint8_t s = 0x6A;
  int i;
  memset(c, 0, sizeof(*c));
  pnp_id3(c, id);
  for (i = 0; i < 4; ++i) pnp_byte(c, (int)(serial >> (8 * i) & 255));
  for (i = 0; i < 64; ++i) {
    int b = c->text[i >> 3] >> (i & 7) & 1;
    s = (uint8_t)(s >> 1 | (((s ^ s >> 1) & 1) ^ b) << 7);
  }
  pnp_byte(c, s);
  pnp_byte(c, 0x0A); pnp_byte(c, 0x10); pnp_byte(c, 0x10);
  pnp_byte(c, 0x82); pnp_byte(c, (int)strlen(name)); pnp_byte(c, 0);
  while (*name) pnp_byte(c, *name++);
}
static void pnp_part(pnp_card *c, const char *id, const char *compat)
{
  ++c->parts;
  pnp_byte(c, 0x15); pnp_id3(c, id); pnp_byte(c, 2);
  if (compat) { pnp_byte(c, 0x1C); pnp_id3(c, compat); }
}
static void pnp_choice(pnp_card *c, int prio) { pnp_byte(c, 0x31); pnp_byte(c, prio); }
static void pnp_choice_end(pnp_card *c) { pnp_byte(c, 0x38); }
static void pnp_irq(pnp_card *c, unsigned mask) { pnp_byte(c, 0x23); pnp_byte(c, (int)(mask & 255)); pnp_byte(c, (int)(mask >> 8)); pnp_byte(c, 1); }
static void pnp_dma(pnp_card *c, int mask, int flags) { pnp_byte(c, 0x2A); pnp_byte(c, mask); pnp_byte(c, flags); }
static void pnp_io(pnp_card *c, int min, int max, int align, int len)
{
  pnp_byte(c, 0x47); pnp_byte(c, c->all16);
  pnp_byte(c, min & 255); pnp_byte(c, min >> 8); pnp_byte(c, max & 255); pnp_byte(c, max >> 8);
  pnp_byte(c, align); pnp_byte(c, len);
}
static inline void pnp_mem(pnp_card *c)
{
  int i;
  pnp_byte(c, 0x81); pnp_byte(c, 9); pnp_byte(c, 0);
  for (i = 0; i < 9; ++i) pnp_byte(c, 0);
}
static void pnp_end(pnp_card *c)
{
  uint8_t s = 0;
  int i;
  pnp_byte(c, 0x79);
  for (i = 9; i < c->len; ++i) s = (uint8_t)(s + c->text[i]);
  pnp_byte(c, (uint8_t)-s);
}
/* The Creative ViBRA16C PnP (CTL0070) as its published description has it: the
   CT4170 here is a relative.  Both parts look at 16 address bits. */
static inline void pnp_vibra16(pnp_card *c, int all16)
{
  pnp_begin(c, "CTL0070", 0x0E8C0070u, "Creative ViBRA16C PnP");
  c->all16 = all16;
  pnp_part(c, "CTL0001", NULL);
  pnp_choice(c, 0);
  pnp_irq(c, 1u << 5); pnp_dma(c, 0x02, 0x08); pnp_dma(c, 0x20, 0x12);
  pnp_io(c, 0x220, 0x220, 1, 16); pnp_io(c, 0x330, 0x330, 1, 2); pnp_io(c, 0x388, 0x388, 1, 4);
  pnp_choice(c, 1);
  pnp_irq(c, 1u << 5 | 1u << 7 | 1u << 9 | 1u << 10); pnp_dma(c, 0x0B, 0x08); pnp_dma(c, 0xE0, 0x12);
  pnp_io(c, 0x220, 0x280, 32, 16); pnp_io(c, 0x300, 0x330, 48, 2); pnp_io(c, 0x388, 0x388, 1, 4);
  pnp_choice(c, 2);
  pnp_irq(c, 1u << 5 | 1u << 7 | 1u << 9 | 1u << 10); pnp_dma(c, 0x0B, 0x08);
  pnp_io(c, 0x220, 0x280, 32, 16);
  pnp_choice_end(c);
  pnp_part(c, "CTL7001", "PNPB02F");
  pnp_choice(c, 0); pnp_io(c, 0x200, 0x200, 1, 8);
  pnp_choice(c, 1); pnp_io(c, 0x200, 0x208, 8, 8);
  pnp_choice_end(c);
  pnp_end(c);
}

static void pnp_power_on(pnp_bus *b)
{
  int i;
  for (i = 0; i < b->n; ++i) {
    pnp_card *c = &b->c[i];
    c->state = PNP_WAIT_KEY;
    c->key = c->csn = c->part = c->driving = 0;
    memset(c->reg, 0, sizeof(c->reg));
  }
}

static void pnp_address(pnp_bus *b, uint8_t v)
{
  int i;
  b->addr = v;
  for (i = 0; i < b->n; ++i) {
    pnp_card *c = &b->c[i];
    uint8_t want = 0x6A;
    int k;
    if (c->state != PNP_WAIT_KEY) continue;
    for (k = 0; k < c->key; ++k) want = (uint8_t)(want >> 1 | ((want ^ want >> 1) & 1) << 7);
    if (v == want) { if (++c->key == 32) { c->key = 0; c->state = PNP_SLEEP; } }
    else c->key = v == 0x6A;
  }
}
static void pnp_data(pnp_bus *b, uint8_t v)
{
  int i;
  ++b->writes;
  for (i = 0; i < b->n; ++i) {
    pnp_card *c = &b->c[i];
    if (c->state == PNP_WAIT_KEY) continue;
    if (b->addr == 0x02) {
      if (v & 1) { memset(c->reg, 0, sizeof(c->reg)); }
      if (v & 4) c->csn = 0;
      if (v & 2) { c->state = PNP_WAIT_KEY; c->key = 0; }
    } else if (b->addr == 0x03) {
      c->state = v != (uint8_t)c->csn ? PNP_SLEEP : v ? PNP_CONFIG : PNP_ISOLATION;
      c->pos = c->bit = c->half = c->out = 0;
    } else if (b->addr == 0x00 && c->state == PNP_ISOLATION) {
      b->rdp = (uint16_t)((unsigned)v << 2 | 3u);
    } else if (b->addr == 0x06 && c->state == PNP_ISOLATION && c->bit == 72) {
      c->csn = v; c->state = PNP_CONFIG; c->pos = 0;
    } else if (c->state == PNP_CONFIG && b->addr == 0x07) {
      c->part = v;
    } else if (c->state == PNP_CONFIG && b->addr >= 0x30 && c->part < c->parts && !c->stuck) {
      if (c->keep10 && b->addr >= 0x60 && b->addr < 0x68 && !(b->addr & 1)) v &= 3;
      if (b->addr == 0x30 && (v & 1) && !(c->reg[c->part][0x30] & 1)) ++b->activations;
      c->reg[c->part][b->addr] = v;
    }
  }
}
/* 1 = it was the read port */
static int pnp_read(pnp_bus *b, uint16_t isa, uint8_t *v)
{
  int i, any = 0;
  if (!b->rdp || isa != b->rdp) return 0;
  ++b->reads;
  *v = 0xFF;
  if (b->addr == 0x01) {
    uint8_t mark;
    for (i = 0; i < b->n; ++i) {
      pnp_card *c = &b->c[i];
      if (c->state == PNP_ISOLATION && c->bit < 72 && (c->text[c->bit >> 3] >> (c->bit & 7) & 1)) any = 1;
    }
    for (i = 0; i < b->n; ++i) {
      pnp_card *c = &b->c[i];
      if (c->state != PNP_ISOLATION || c->bit >= 72) continue;
      mark = c->half ? 0xAA : 0x55;
      if (any) *v = mark;
      if (any && !(c->text[c->bit >> 3] >> (c->bit & 7) & 1)) c->out = 1;
      if (c->half) { ++c->bit; if (c->out) c->state = PNP_SLEEP; }
      c->half = !c->half;
    }
  } else {
    for (i = 0; i < b->n; ++i) {
      pnp_card *c = &b->c[i];
      if (c->state != PNP_CONFIG) continue;
      if (b->addr == 0x05) *v = 1;
      else if (b->addr == 0x04) *v = c->pos < c->len ? c->text[c->pos++] : 0xFF;
      else if (b->addr == 0x06) *v = (uint8_t)c->csn;
      else if (b->addr == 0x07) *v = (uint8_t)c->part;
      else if (b->addr >= 0x30 && c->part < c->parts) *v = c->reg[c->part][b->addr];
    }
  }
  if (b->busy_port == isa) *v = 0x12;
  return 1;
}
/* The offset of host port `hp` in port range `r` of a part that is on; -1 = not there. */
static int pnp_at(const pnp_bus *b, int card, int part, int r, unsigned len, uint16_t hp)
{
  const uint8_t *g = b->c[card].reg[part];
  unsigned base = (unsigned)g[0x60 + 2 * r] << 8 | g[0x61 + 2 * r];
  unsigned at = b->c[card].all16 ? hp : hp & 0x3FFu;
  if (!(g[0x30] & 1) || !base) return -1;
  if (!b->c[card].all16) base &= 0x3FFu;
  return at >= base && at < base + len ? (int)(at - base) : -1;
}
#endif
