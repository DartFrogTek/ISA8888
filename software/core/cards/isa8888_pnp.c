/* SPDX-License-Identifier: MIT */
/* ISA Plug and Play: see isa8888_pnp.h. */
#include "isa8888_pnp.h"
#include "isa8888_ortec.h"
#include "../include/isa8888/setup.h"
#include <string.h>

#define PNP_ADDRESS 0x279u

/* card control registers */
#define R_READ_PORT 0x00
#define R_ISOLATE   0x01
#define R_CONTROL   0x02   /* 01h reset every part, 02h wait for the key, 04h forget the card numbers */
#define R_WAKE      0x03
#define R_DATA      0x04
#define R_STATUS    0x05
#define R_CSN       0x06
#define R_PART      0x07
#define R_ACTIVE    0x30
#define R_MEM       0x40
#define R_IO        0x60
#define R_IRQ       0x70
#define R_DMA       0x74
#define DMA_NONE    4

#define MAX_DESCRIPTION 4096u   /* bytes of one card's description */
#define MAX_CHOICES 16
#define ID_NE2000   0x41D080D6ul /* PNP80D6, the compatible ID of an NE2000 */
#define ID_RESERVED 0x41D0FFFFul /* PNPFFFF: only says that the card has a port, not a part to switch on */

typedef struct pnp_ctx {
  const isa8888_backend *be;
  uint16_t alias, rd;            /* rd: host port of READ_DATA */
} pnp_ctx;

/* what one choice of a part asks for */
typedef struct pnp_res {
  uint8_t n_io, n_irq, n_dma, mem, prio;
  struct { uint16_t min, max; uint8_t align, len, all16; } io[ISA8888_PNP_IO];
  uint16_t irq[2];
  uint8_t dma[2], dma16[2];      /* channel bits; 1 = 16-bit transfers only */
  uint8_t io_more;
} pnp_res;

typedef struct pnp_used {
  struct { uint16_t first, last; } io[16 + ISA8888_PNP_PARTS * ISA8888_PNP_IO];
  int n;
  uint16_t irq;
  uint8_t dma;
  uint8_t net;                   /* 300h and IRQ 3 are kept for an NE2000 */
  uint8_t midi;                  /* a card without Plug and Play has MIDI at 330h (a PicoGUS) */
} pnp_used;

#define T(x) do { if ((x) != 0) return -1; } while (0)

static void wait_us(const pnp_ctx *c, uint32_t us)
{
  uint64_t t;
  if (c->be->spin_us) { c->be->spin_us(c->be->ctx, us); return; }
  if (!c->be->now_us) return;
  t = c->be->now_us(c->be->ctx) + us;
  while (c->be->now_us(c->be->ctx) < t) { }
}
/* A card write and then a read: the bridges pass a write on when they like, and
   behind an ASM1083 a config access right after one can freeze the PC
   (docs/isa8888/asm1083.md).  279h is write-only on Plug and Play cards, and a
   read there does not count as one of the isolation's. */
static int out(const pnp_ctx *c, uint16_t hp, uint8_t v)
{
  T(c->be->port_write(c->be->ctx, hp, v));
  return c->be->port_read(c->be->ctx, isa8888_setup_port(c->alias, PNP_ADDRESS), &v) != 0 ? -1 : 0;
}
static int addr(const pnp_ctx *c, uint8_t reg)
{
  T(out(c, isa8888_setup_port(c->alias, PNP_ADDRESS), reg));
  wait_us(c, 20);
  return 0;
}
static int put(const pnp_ctx *c, uint8_t reg, uint8_t v)
{
  T(addr(c, reg));
  T(out(c, isa8888_setup_pnp_port(c->alias), v));
  wait_us(c, 20);
  return 0;
}
static int get(const pnp_ctx *c, uint8_t reg, uint8_t *v)
{
  T(addr(c, reg));
  return c->be->port_read(c->be->ctx, c->rd, v) != 0 ? -1 : 0;
}
static int get16(const pnp_ctx *c, uint8_t reg, uint16_t *v)
{
  uint8_t h, l;
  T(get(c, reg, &h));
  T(get(c, (uint8_t)(reg + 1u), &l));
  *v = (uint16_t)((unsigned)h << 8 | l);
  return 0;
}

/* The 34 writes that wake every Plug and Play logic. */
static int key(const pnp_ctx *c)
{
  uint8_t v = 0x6A;
  int i;
  T(addr(c, 0));
  T(addr(c, 0));
  for (i = 0; i < 32; ++i) {
    T(addr(c, v));
    v = (uint8_t)(v >> 1 | ((v ^ v >> 1) & 1u) << 7);
  }
  return 0;
}
static int wait_for_key(const pnp_ctx *c) { return put(c, R_CONTROL, 0x02); }

/* One card with no number yet drives its 72-bit identifier, the others drop
   out.  1 = got one, 0 = none (or two devices on the read port), -1 = failed. */
static int isolate(const pnp_ctx *c, uint8_t *id)
{
  uint8_t sum = 0x6A, a, b;
  int i, bit;
  memset(id, 0, 9);
  T(addr(c, R_ISOLATE));
  wait_us(c, 1000);
  for (i = 0; i < 72; ++i) {
    T(c->be->port_read(c->be->ctx, c->rd, &a));
    wait_us(c, 250);
    T(c->be->port_read(c->be->ctx, c->rd, &b));
    wait_us(c, 250);
    bit = a == 0x55 && b == 0xAA;
    if (bit) id[i >> 3] |= (uint8_t)(1u << (i & 7));
    if (i < 64) sum = (uint8_t)(sum >> 1 | (((sum ^ sum >> 1) & 1u) ^ (unsigned)bit) << 7);
  }
  return sum == id[8] && (id[0] | id[1]) != 0;
}

/* the next byte of the selected card's description */
static int data(const pnp_ctx *c, uint8_t *v)
{
  uint8_t s;
  int i;
  for (i = 0; i < 40; ++i) {
    T(get(c, R_STATUS, &s));
    if (s & 1) return get(c, R_DATA, v);
    wait_us(c, 100);
  }
  *v = 0xFF;
  return 1;
}

static uint32_t id_of(const uint8_t *b)
{
  return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
void isa8888_pnp_id(uint32_t id, char *out)
{
  static const char hex[] = "0123456789ABCDEF";
  int i;
  out[0] = (char)('@' + (id >> 26 & 31u));
  out[1] = (char)('@' + (id >> 21 & 31u));
  out[2] = (char)('@' + (id >> 16 & 31u));
  for (i = 0; i < 4; ++i) out[3 + i] = hex[id >> (12 - 4 * i) & 15u];
  out[7] = 0;
}

/* ---- what is free ---- */

static void use_io(pnp_used *u, unsigned first, unsigned last)
{
  if (u->n >= (int)(sizeof(u->io) / sizeof(u->io[0]))) return;
  u->io[u->n].first = (uint16_t)first;
  u->io[u->n++].last = (uint16_t)last;
}
static void used_by(const isa8888_found *f, uint16_t read_port, pnp_used *u)
{
  memset(u, 0, sizeof(*u));
  use_io(u, PNP_ADDRESS, PNP_ADDRESS);
  use_io(u, read_port, read_port);
  if (f->fdc) { use_io(u, 0x3F0, 0x3F7); u->irq |= 1u << 6; u->dma |= 1u << 2; }
  if (f->gus) { use_io(u, 0x240, 0x24F); use_io(u, 0x340, 0x34F); u->irq |= 1u << 5; u->dma |= 1u << 1; }
  if (f->ne2k) { use_io(u, 0x300, 0x31F); u->irq |= 1u << 3; }
  if (f->picomem) use_io(u, 0x2A0, 0x2A7);
  if (f->pgfx) use_io(u, 0x2A0, 0x2AF);
  if (f->ortec) use_io(u, ISA8888_ORTEC_PORT, ISA8888_ORTEC_PORT_LAST);
  if (f->video) use_io(u, 0x3B0, 0x3DF);
  if (f->sb) {
    use_io(u, 0x220, 0x22F);
    use_io(u, 0x388, 0x38B);
    if (f->sb_major >= 4) use_io(u, 0x330, 0x331);
    u->irq |= (uint16_t)(1u << (f->sb_irq == 2 ? 9 : f->sb_irq ? f->sb_irq : f->gus ? 7 : 5));
    u->dma |= (uint8_t)(1u << (f->sb_dma ? f->sb_dma : f->gus ? 3 : 1));
  }
}
static int io_free(const pnp_used *u, uint16_t alias, unsigned first, unsigned len)
{
  unsigned last = first + len - 1u;
  int i;
  if (first < 0x200u || last > 0x3FFu) return 0;
  if ((uint16_t)(isa8888_setup_port(alias, (uint16_t)last) - isa8888_setup_port(alias, (uint16_t)first)) != len - 1u) return 0;
  for (i = 0; i < u->n; ++i)
    if (first <= u->io[i].last && last >= u->io[i].first) return 0;
  return 1;
}

/* Fills t (ports, IRQ, DMA) from r and what the part needs besides (always);
   1 = it fits, and `u` then has it too. */
static int fits(const pnp_res *always, const pnp_res *r, uint16_t alias, pnp_used *u, isa8888_pnp_part *t)
{
  static const uint8_t order[6] = { 5, 7, 3, 4, 9, 6 }, order_net[6] = { 3, 5, 7, 4, 9, 6 };
  const int net = t->compat == ID_NE2000 || t->id == ID_NE2000;
  const int kept = u->net && !net;          /* 300h and IRQ 3 are not for this one */
  const uint8_t *irq_order = net ? order_net : order;
  pnp_used w = *u;
  const pnp_res *s;
  int k, i, j, n_irq = 0, n_dma = 0;
  uint32_t p;
  t->n_io = 0;
  t->irq = t->dma = 0;
  for (k = 0; k < 2; ++k) {
    if ((s = k ? r : always) == NULL) continue;
    if (s->io_more) return 0;
    for (i = 0; i < s->n_io; ++i) {
      if (t->n_io >= ISA8888_PNP_IO) return 0;
      p = s->io[i].min;
      /* every program here looks for an NE2000 at 300h */
      if (net && s->io[i].min <= 0x300u && s->io[i].max >= 0x300u && io_free(&w, alias, 0x300, s->io[i].len)) p = 0x300;
      else
        for (; p <= s->io[i].max; p += s->io[i].align ? s->io[i].align : 1u)
          if (io_free(&w, alias, (unsigned)p, s->io[i].len) && !(kept && p <= 0x31Fu && p + s->io[i].len > 0x300u)) break;
      if (p > s->io[i].max) return 0;
      if (w.midi && i && p == 0x330 && s->io[i].len <= 2) {   /* another card's MIDI is there: this one's stays off */
        t->io[t->n_io] = t->base[t->n_io] = 0;
        ++t->n_io;
        continue;
      }
      use_io(&w, (unsigned)p, (unsigned)p + s->io[i].len - 1u);
      t->io[t->n_io] = (uint16_t)p;
      t->base[t->n_io++] = s->io[i].all16 ? isa8888_setup_port(alias, (uint16_t)p) : (uint16_t)p;
    }
    for (i = 0; i < s->n_irq; ++i) {
      if (n_irq++) continue;                /* a second IRQ stays off */
      for (j = 0; j < 6; ++j) {
        unsigned q = irq_order[j];
        if (((s->irq[i] >> q & 1u) || (q == 9 && (s->irq[i] & 4u))) && !(w.irq >> q & 1u) && !(kept && q == 3)) break;
      }
      if (j == 6) return 0;
      t->irq = irq_order[j];
      w.irq |= (uint16_t)(1u << t->irq);
    }
    for (i = 0; i < s->n_dma; ++i) {
      if (n_dma++) continue;                /* the second is a 16-bit one, or for recording */
      if (s->dma16[i]) return 0;
      j = (s->dma[i] & 2u) && !(w.dma & 2u) ? 1 : (s->dma[i] & 8u) && !(w.dma & 8u) ? 3 : 0;
      if (!j) return 0;
      t->dma = (uint8_t)j;
      w.dma |= (uint8_t)(1u << j);
    }
  }
  *u = w;
  return 1;
}

/* ---- a card's description ---- */

static void add_res(pnp_res *r, uint8_t tag, const uint8_t *b, int n)
{
  int i;
  switch (tag) {
  case 0x04:                                /* IRQ */
    if (n >= 2 && r->n_irq < 2) r->irq[r->n_irq++] = (uint16_t)(b[0] | (unsigned)b[1] << 8);
    break;
  case 0x05:                                /* DMA */
    if (n >= 2 && r->n_dma < 2) {
      r->dma16[r->n_dma] = (uint8_t)((b[1] & 3u) == 2u || !(b[0] & 0x0Fu));
      r->dma[r->n_dma++] = b[0];
    }
    break;
  case 0x08:                                /* ports */
  case 0x09:                                /* ports at a fixed place, 10 bits */
    if (r->n_io >= ISA8888_PNP_IO) { r->io_more = 1; break; }
    i = r->n_io++;
    if (tag == 0x09) {
      r->io[i].min = r->io[i].max = (uint16_t)((b[0] | (unsigned)b[1] << 8) & 0x3FFu);
      r->io[i].align = 1; r->io[i].len = b[2]; r->io[i].all16 = 0;
    } else {
      r->io[i].all16 = b[0] & 1u;
      r->io[i].min = (uint16_t)(b[1] | (unsigned)b[2] << 8);
      r->io[i].max = (uint16_t)(b[3] | (unsigned)b[4] << 8);
      r->io[i].align = b[5]; r->io[i].len = b[6];
    }
    if (!r->io[i].len) r->n_io--;
    break;
  default:
    break;
  }
}

/* the maker's best choice first; a part's ports, IRQ and DMA, or why not */
static void choose(isa8888_pnp_part *t, const pnp_res *always, const pnp_res *ch, int n, uint16_t alias, pnp_used *u)
{
  int prio, i;
  const int net = t->compat == ID_NE2000 || t->id == ID_NE2000;   /* its memory is only for a boot ROM */
  if (t->id == ID_RESERVED) return;
  if (always->mem && !net) { t->state = ISA8888_PNP_MEMORY; return; }
  t->state = ISA8888_PNP_SET;
  if (!n && fits(always, NULL, alias, u, t)) return;
  for (prio = 0; prio < 3; ++prio)
    for (i = 0; i < n; ++i)
      if (ch[i].prio == prio && (!ch[i].mem || net) && fits(always, &ch[i], alias, u, t)) return;
  t->state = ISA8888_PNP_NO_FIT;
  t->n_io = 0;
  t->irq = t->dma = 0;
  memset(t->io, 0, sizeof(t->io));
  memset(t->base, 0, sizeof(t->base));
}

/* Reads the selected card's description.  0 = done, 1 = it ends too
   early, 2 = read to its end but the checksum or the ID is wrong, -1 = an access
   failed.  Without `u` it lists the card's parts; with it, on the second reading,
   it chooses for those that are not on.  ch has MAX_CHOICES. */
static int describe(const pnp_ctx *c, int card, isa8888_pnp *p, pnp_used *u, pnp_res *ch)
{
  isa8888_pnp_card *k = &p->card[card];
  isa8888_pnp_part *t = NULL;
  pnp_res always, extra, *r = &always;
  uint8_t sum = 0, b[9], v, tag;
  unsigned pos = 0, len, i, number = 0;
  int n = 0, e, wrong = 0, next = p->n_parts;
#define NEXT(x) do { if ((e = data(c, &(x))) != 0) return e < 0 ? -1 : 1; sum = (uint8_t)(sum + (x)); ++pos; } while (0)

  if (u)
    for (next = 0; next < p->n_parts && p->part[next].card != card; ++next) { }
  memset(&always, 0, sizeof(always));
  for (i = 0; i < 9; ++i) { if ((e = data(c, &v)) != 0) return e < 0 ? -1 : 1; b[i] = v; }
  if (id_of(b) != k->id) wrong = 1;
  while (pos < MAX_DESCRIPTION) {
    NEXT(v);
    if (v & 0x80) {
      tag = v;
      NEXT(b[0]);
      NEXT(b[1]);
      len = b[0] | (unsigned)b[1] << 8;
    } else {
      tag = (uint8_t)(v >> 3 & 15u);
      len = v & 7u;
    }
    memset(b, 0, sizeof(b));
    if (tag == 0x02 || tag == 0x0F) {       /* a new part, or the end: the last part is complete */
      if (t && u && t->state != ISA8888_PNP_ON) choose(t, &always, ch, n, c->alias, u);
      t = NULL;
    }
    for (i = 0; i < len; ++i) {
      NEXT(v);
      if (i < sizeof(b)) b[i] = v;
      if (tag == 0x82 && !number && i < sizeof(k->name) - 1u) k->name[i] = (char)(v >= 32 && v < 127 ? v : ' ');
    }
    if (tag == 0x0F) return wrong || (sum != 0 && b[0] != 0) ? 2 : 0;   /* a checksum byte of 0 = not checked */
    if (tag == 0x02) {
      if (u) {
        if (next < p->n_parts && p->part[next].card == card) t = &p->part[next++];
      } else if (p->n_parts < ISA8888_PNP_PARTS) {
        t = &p->part[p->n_parts++];
        t->card = (uint8_t)card;
        t->number = (uint8_t)number;
        t->id = id_of(b);
      } else p->more = 1;
      ++number;
      n = 0;
      memset(&always, 0, sizeof(always));
      r = &always;
    } else if (!t) {
      continue;
    } else if (tag == 0x03) {
      if (!t->compat) t->compat = id_of(b);
    } else if (tag == 0x06) {
      if (n < MAX_CHOICES) {
        r = &ch[n++];
        memset(r, 0, sizeof(*r));
        r->prio = (uint8_t)(len ? b[0] & 3u : 1u);
      } else {
        r = &extra;                         /* choices beyond the room: read past */
        memset(r, 0, sizeof(*r));
      }
    } else if (tag == 0x07) {
      r = &always;
    } else if (tag == 0x81 || tag == 0x85 || tag == 0x86) {
      r->mem = 1;
    } else {
      if (!u && tag == 0x04) t->irq = 1;    /* for part_read */
      if (!u && tag == 0x05) t->dma = 1;
      add_res(r, tag, b, (int)len);
    }
  }
  return 1;
#undef NEXT
}

/* ---- the parts' registers; the card is selected ---- */

/* describe() left 1 in irq and dma if the description has them.  Without one the
   register means nothing (2026-12-26: a modem with no DMA reads back channel 1). */
static int part_read(const pnp_ctx *c, isa8888_pnp_part *t)
{
  const int irq = t->irq, dma = t->dma;
  uint8_t v;
  int i;
  t->irq = t->dma = 0;
  T(put(c, R_PART, t->number));
  T(get(c, R_ACTIVE, &v));
  if (v == 0xFF || !(v & 1u)) return 0;
  t->state = ISA8888_PNP_ON;
  t->n_io = 0;
  for (i = 0; i < ISA8888_PNP_IO; ++i) {
    T(get16(c, (uint8_t)(R_IO + 2 * i), &t->base[i]));
    t->io[i] = (uint16_t)(t->base[i] & 0x3FFu);
    if (t->base[i] == 0xFFFFu) { t->io[i] = t->base[i] = 0; break; }
    if (t->base[i]) t->n_io = (uint8_t)(i + 1);   /* 0 = that range is off, one after it may be on */
  }
  if (irq) {
    T(get(c, R_IRQ, &v));
    t->irq = (uint8_t)(v & 15u);
  }
  if (dma) {
    T(get(c, R_DMA, &v));
    t->dma = (uint8_t)((v & 7u) == DMA_NONE ? 0 : v & 7u);
  }
  return 0;
}

/* what a part that is on has, so that no other gets it */
static void part_reserve(pnp_used *u, const isa8888_pnp_part *t)
{
  int i;
  for (i = 0; i < t->n_io; ++i)             /* the length is not in its registers */
    if (t->io[i]) use_io(u, t->io[i], t->io[i] + (t->io[i] & 0x0Fu ? 7u : 15u));
  if (t->irq) u->irq |= (uint16_t)(1u << t->irq);
  if (t->dma) u->dma |= (uint8_t)(1u << t->dma);
}

static int part_write(const pnp_ctx *c, isa8888_pnp_part *t)
{
  uint16_t w;
  uint8_t v;
  int i, ok = 1;
  T(put(c, R_PART, t->number));
  T(put(c, R_MEM, 0));                      /* no card memory: address 0 = off */
  T(put(c, R_MEM + 1, 0));
  for (i = 0; i < t->n_io; ++i) {
    T(put(c, (uint8_t)(R_IO + 2 * i), (uint8_t)(t->base[i] >> 8)));
    T(put(c, (uint8_t)(R_IO + 2 * i + 1), (uint8_t)t->base[i]));
    T(get16(c, (uint8_t)(R_IO + 2 * i), &w));
    /* a card that keeps only the low 10 bits may well look at no more: the
       ports then show it */
    if (((w ^ t->base[i]) & 0x3FFu) != 0) ok = 0;
    t->base[i] = w;
  }
  if (t->irq) {
    T(put(c, R_IRQ, t->irq));
    T(get(c, R_IRQ, &v));
    if ((v & 15u) != t->irq) ok = 0;
  }
  if (t->dma) {
    T(put(c, R_DMA, t->dma));
    T(get(c, R_DMA, &v));
    if ((v & 7u) != t->dma) ok = 0;
    T(put(c, R_DMA + 1, DMA_NONE));
  }
  if (!ok) { t->state = ISA8888_PNP_REFUSED; return 0; }
  T(put(c, R_ACTIVE, 1));
  wait_us(c, 500);
  T(get(c, R_ACTIVE, &v));
  if (v == 0xFF || !(v & 1u)) t->state = ISA8888_PNP_REFUSED;
  return 0;
}

int isa8888_pnp_setup(const isa8888_backend *be, uint16_t alias, isa8888_found *f, isa8888_pnp *p)
{
  /* free ports of the 200h-27Fh window, 4n+3 as the specification wants */
  static const uint16_t read_port[4] = { 0x273, 0x263, 0x213, 0x203 };
  static pnp_res ch[MAX_CHOICES];           /* 16-bit DOS: not on its stack */
  static pnp_used u;
  pnp_ctx c;
  uint8_t id[9];
  int i, j, e, set = 0;

  memset(p, 0, sizeof(*p));
  c.be = be;
  c.alias = alias;
  c.rd = 0;
  T(wait_for_key(&c));
  wait_us(&c, 1000);
  T(key(&c));
  T(put(&c, R_CONTROL, 0x04));              /* not 01h too: it would switch off what works */
  wait_us(&c, 2000);
  T(wait_for_key(&c));

  for (i = 0; i < 4 && !p->n_cards; ++i) {
    p->read_port = read_port[i];
    c.rd = isa8888_setup_port(alias, p->read_port);
    T(key(&c));
    for (j = 1; ; ++j) {
      T(put(&c, R_WAKE, 0));                /* every card without a number */
      T(put(&c, R_READ_PORT, (uint8_t)(p->read_port >> 2)));
      wait_us(&c, 1000);
      if ((e = isolate(&c, id)) < 0) return -1;
      if (!e) break;
      if (j > ISA8888_PNP_CARDS) { p->more = 1; break; }
      T(put(&c, R_CSN, (uint8_t)j));
      wait_us(&c, 250);
      p->card[j - 1].id = id_of(id);
      p->card[j - 1].serial = (uint32_t)id[7] << 24 | (uint32_t)id[6] << 16 | (uint32_t)id[5] << 8 | id[4];
      p->n_cards = j;
    }
    T(wait_for_key(&c));
  }
  if (!p->n_cards) { p->read_port = 0; return 0; }

  used_by(f, p->read_port, &u);
  /* first what every part has: some cards are on from the start */
  T(key(&c));
  for (i = 0; i < p->n_cards; ++i) {
    int first = p->n_parts;
    T(put(&c, R_WAKE, (uint8_t)(i + 1)));
    wait_us(&c, 250);
    if ((e = describe(&c, i, p, NULL, ch)) < 0) return -1;
    for (j = first; j < p->n_parts; ++j) {
      if (e == 1) p->part[j].irq = p->part[j].dma = 1;   /* not readable to the end */
      T(part_read(&c, &p->part[j]));
      if (p->part[j].state == ISA8888_PNP_ON) part_reserve(&u, &p->part[j]);
      else if (p->part[j].compat == ID_NE2000 || p->part[j].id == ID_NE2000) u.net = 1;
    }
  }
  T(wait_for_key(&c));
  if (u.net && f->ne2k) {
    /* An NE2000 answered at 300h before, and a Plug and Play one says it is off.
       If 300h is silent now, that was this card (seen 2026-12-26: an EDI0119) and
       it is switched on again; if not, another card has 300h. */
    T(be->port_read(be->ctx, isa8888_setup_port(alias, 0x300), &f->ne2k_cr));
    if (f->ne2k_cr == 0xFF) {
      f->ne2k = 0;
      used_by(f, p->read_port, &u);
      for (j = 0; j < p->n_parts; ++j)
        if (p->part[j].state == ISA8888_PNP_ON) part_reserve(&u, &p->part[j]);
      u.net = 1;
    } else u.net = 0;
  }
  if (io_free(&u, alias, 0x330, 2)) {
    uint8_t v;
    T(be->port_read(be->ctx, isa8888_setup_port(alias, 0x331), &v));
    u.midi = v != 0xFF;
  }
  /* then the others */
  T(key(&c));
  for (i = 0; i < p->n_cards; ++i) {
    T(put(&c, R_WAKE, (uint8_t)(i + 1)));
    wait_us(&c, 250);
    if ((e = describe(&c, i, p, &u, ch)) < 0) return -1;
    p->card[i].sum_ok = !e;
    for (j = 0; j < p->n_parts; ++j) {
      isa8888_pnp_part *t = &p->part[j];
      if (t->card != i || t->state == ISA8888_PNP_ON) continue;
      if (e == 1) { t->state = ISA8888_PNP_OFF; t->n_io = t->irq = t->dma = 0; }
      else if (t->state == ISA8888_PNP_SET) {
        T(part_write(&c, t));
        set |= t->state == ISA8888_PNP_SET;
      }
    }
  }
  T(wait_for_key(&c));
  if (set && !f->sb) T(isa8888_find_sb(be, alias, f));
  if (set && !f->ne2k) {
    T(be->port_read(be->ctx, isa8888_setup_port(alias, 0x300), &f->ne2k_cr));
    f->ne2k = f->ne2k_cr != 0xFF;
  }

  for (i = 0; i < p->n_parts; ++i) {
    isa8888_pnp_part *t = &p->part[i];
    if ((t->state != ISA8888_PNP_SET && t->state != ISA8888_PNP_ON) || !t->n_io || t->io[0] != 0x220) continue;
    if (!f->sb && t->state == ISA8888_PNP_SET && t->base[0] == 0x220) {
      /* its description may be wrong about the address bits: once more with all 16 */
      T(key(&c));
      T(put(&c, R_WAKE, (uint8_t)(t->card + 1)));
      wait_us(&c, 250);
      T(put(&c, R_PART, t->number));
      T(put(&c, R_ACTIVE, 0));
      for (j = 0; j < t->n_io; ++j) if (t->io[j]) t->base[j] = isa8888_setup_port(alias, t->io[j]);
      T(part_write(&c, t));
      T(wait_for_key(&c));
      T(isa8888_find_sb(be, alias, f));
    }
    if (!f->sb) continue;
    f->sb_pnp = 1;
    f->sb_irq = (uint8_t)(t->irq == 9 ? 2 : t->irq);
    f->sb_dma = t->dma;
  }
  return 0;
}

int isa8888_pnp_switch_on(const isa8888_backend *be, uint16_t alias, const isa8888_pnp *p, isa8888_pnp_part *t, const uint16_t *base, int n_io)
{
  pnp_ctx c;
  int i;
  if (!p->n_cards || t->state == ISA8888_PNP_ON || t->state == ISA8888_PNP_SET || n_io < 1 || n_io > ISA8888_PNP_IO) return 0;
  c.be = be;
  c.alias = alias;
  c.rd = isa8888_setup_port(alias, p->read_port);
  /* the part is off, so nothing may answer where it is to go */
  for (i = 0; i < n_io; ++i) {
    int k, n = i ? 1 : 8;
    uint8_t v;
    for (k = 0; k < n; ++k) {
      T(be->port_read(be->ctx, (uint16_t)(base[i] + k), &v));
      if (v != 0xFF) { t->state = ISA8888_PNP_NO_FIT; return 0; }
    }
  }
  t->irq = t->dma = 0;
  t->n_io = (uint8_t)n_io;
  for (i = 0; i < n_io; ++i) { t->base[i] = base[i]; t->io[i] = (uint16_t)(base[i] & 0x3FFu); }
  t->state = ISA8888_PNP_SET;
  T(key(&c));
  T(put(&c, R_WAKE, (uint8_t)(t->card + 1)));
  wait_us(&c, 250);
  T(part_write(&c, t));
  return wait_for_key(&c);
}

#undef T   /* it8888ctl and it8dos include this file */
