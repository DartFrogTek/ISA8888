/* SPDX-License-Identifier: MIT */
/* A made-up SCSI card (NCR 5380 inside a 53C400A or 53C400) with drives on its
   bus, for tests.  The bus is worked out line by line from what the chip and
   the drive assert, with lines held low and lines joined together on request.
   Plain data: a caller can keep it in a file. */
#ifndef SCSI_CARD_H
#define SCSI_CARD_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* byte `at` of the transfer that starts at sector lba: a caller with no room for a disk in memory has its own */
#ifndef SC_GET
#define SC_GET(c, lba, at) ((c)->disk[(size_t)(lba) * 512u + (at)])
#define SC_PUT(c, lba, at, v) ((c)->disk[(size_t)(lba) * 512u + (at)] = (v))
#endif

enum { SC_FREE = 0, SC_SELECTED, SC_BYTE, SC_ACKED };
#define SC_SEL (1ul << 9)
#define SC_BSY (1ul << 10)
#define SC_ATN (1ul << 11)
#define SC_ACK (1ul << 12)
#define SC_REQ (1ul << 13)
#define SC_MSG (1ul << 14)
#define SC_CD  (1ul << 15)
#define SC_IO  (1ul << 16)
#define SC_RST (1ul << 17)
typedef struct scsi_card {
  int plain400;               /* the 53C400's layout: own registers at +0, 5380 at +8 */
  uint8_t drives;             /* a bit for each SCSI ID */
  uint32_t held;              /* lines held low */
  uint32_t joined;            /* lines joined together */
  uint32_t cut;               /* chip's lines that do not reach the drive */
  int hang_at;                /* the drive stops asking after this many bytes (0 = never) */
  int early;                  /* the drive drops the bus after the command */
  int no_parity;
  int spikes;                 /* BSY comes on for one look out of this many (0 = never) */
  uint32_t looks;
  int again;                  /* the drive wants its message again and again */
  uint32_t blocks;
  uint8_t *disk;              /* blocks * 512 bytes that can be written; NULL = a fixed pattern, write-protected */
  int lose;                   /* a write is answered with "good" and thrown away */
  int refuse;                 /* one write out of this many is answered with 3/0C/02, and lost (0 = never) */
  int greedy;                 /* a write asks for one byte more than it should */
  int asleep;                 /* answers nowhere until it has had its key */
  uint16_t base;              /* where it answers after that */
  int key_at;
  int wide;                   /* a DTC436: the buffer is 16 bits wide, and a byte access loses the other half */
  int early_irq;                  /* the 5380 calls a block before the end */
  int drops;                  /* a transfer that goes wrong takes the chip off the bus until its next key */
  int torn;                   /* so many looks at the end of every phase see old and new lines mixed */
  int no_end;                 /* the 5380 gives no sign of the end */
  int no_buf;                 /* the 128-byte buffer is never ready */
  int buf_bad;                /* one byte of every so many through it is wrong (0 = never) */
  /* state */
  uint8_t odr, icr, mode, tcr, csr;
  int st, id, attention;
  uint8_t phase, cdb[10], key, msg, sense, asc;
  uint32_t at, n, resets, writes_seen;
  int dma;                    /* 1 = from the drive, 2 = to it: waits for the block count */
  int run, irq, end, sent;    /* the buffer has the bus; the 5380's calls */
  uint8_t left, buf[128];     /* blocks still to come over the bus */
  int tear, torn_rst;
  int have;                   /* bytes in the buffer */
  uint32_t through, touched;  /* bytes through the buffer; accesses that were not allowed */
} scsi_card;

static uint32_t sc_par(uint8_t v) { int i, k = 0; for (i = 0; i < 8; ++i) k += v >> i & 1; return k & 1 ? 0 : 1ul << 8; }
static uint8_t sc_block(uint32_t lba, uint32_t i)   /* a PC boot sector, then a pattern */
{
  if (!lba && i == 510) return 0x55;
  if (!lba && i == 511) return 0xAA;
  return (uint8_t)(i * 7 + lba * 13 + (i >> 8));
}
static uint32_t sc_lba(const scsi_card *c) { return (uint32_t)c->cdb[2] << 24 | (uint32_t)c->cdb[3] << 16 | (uint32_t)c->cdb[4] << 8 | c->cdb[5]; }
static uint8_t sc_in(const scsi_card *c)
{
  static const char inq[37] = "\0\0\2\2\x1F\0\0\0QUANTUM FIREBALL1       1.0 ";
  if (c->phase == 0x0C) return c->key ? 2 : 0;
  if (c->phase == 0x1C) return 0;
  switch (c->cdb[0]) {
    case 0x12: return c->at < 36 ? (uint8_t)inq[c->at] : 0;
    case 0x03: return c->at == 0 ? 0x70 : c->at == 2 ? c->sense : c->at == 7 ? 10 : c->at == 12 ? c->asc : 0;
    case 0x25: { uint32_t l = c->blocks - 1; return c->at < 4 ? (uint8_t)(l >> (24 - 8 * c->at)) : c->at == 6 ? 2 : 0; }
    default: {
      uint32_t lba = sc_lba(c);
      if (c->disk) return lba + c->at / 512 < c->blocks ? SC_GET(c, lba, c->at) : 0xEE;
      return sc_block(lba + c->at / 512, c->at % 512);
    }
  }
}
static uint32_t sc_drive(const scsi_card *c)        /* what the drive asserts */
{
  uint32_t r;
  if (c->st == SC_FREE) return 0;
  r = SC_BSY;
  if (c->st == SC_SELECTED) return r;
  r |= (uint32_t)(c->phase & 0x10 ? SC_MSG : 0) | (c->phase & 8 ? SC_CD : 0) | (c->phase & 4 ? SC_IO : 0);
  if (c->st == SC_BYTE && !(c->hang_at && c->at >= (uint32_t)c->hang_at)) r |= SC_REQ;
  if (c->phase & 4) { uint8_t v = sc_in(c); r |= v; if (!c->no_parity) r |= sc_par(v); }
  return r;
}
static uint32_t sc_chip(const scsi_card *c, uint32_t drive)
{
  uint32_t r = 0;
  uint8_t ph = (uint8_t)((drive & SC_MSG ? 4 : 0) | (drive & SC_CD ? 2 : 0) | (drive & SC_IO ? 1 : 0));
  if (c->icr & 0x80) r |= SC_RST;
  if (c->icr & 0x08) r |= SC_BSY;
  if (c->icr & 0x04) r |= SC_SEL;
  if (c->mode & 1) r |= SC_BSY | c->odr;
  if (c->mode & 0x40) r |= (c->tcr & 8 ? SC_REQ : 0) | (c->tcr & 4 ? SC_MSG : 0) | (c->tcr & 2 ? SC_CD : 0) | (c->tcr & 1 ? SC_IO : 0);
  else r |= (c->icr & 0x10 ? SC_ACK : 0) | (c->icr & 2 ? SC_ATN : 0);
  if ((c->icr & 1) && ((c->mode & 0x40) || (!(drive & SC_IO) && ph == (c->tcr & 7)))) r |= c->odr | sc_par(c->odr);
  return r;
}
static uint32_t sc_bus(const scsi_card *c)
{
  uint32_t d = sc_drive(c), r = d | sc_chip(c, d) | c->held;
  if (r & c->joined) r |= c->joined;
  return r;
}
static void sc_phase(scsi_card *c, uint8_t ph, uint32_t n) { c->phase = ph; c->n = n; c->at = 0; c->st = SC_BYTE; }
static void sc_after(scsi_card *c)                  /* a phase is over */
{
  uint32_t n;
  c->tear = c->torn;
  switch (c->phase) {
    case 0x18:
      if (c->again) { sc_phase(c, 0x18, 1); return; }
      if (c->msg == 0 || c->msg == 6) { c->st = SC_FREE; return; }   /* as BlueSCSI: "complete" and "abort" end it */
      sc_phase(c, 8, 6); return;
    case 0x08:
      if (c->early) { c->st = SC_FREE; return; }
      c->key = 0;
      n = 0;
      if (c->attention && c->cdb[0] != 0x12 && c->cdb[0] != 3) {   /* "I was reset" */
        c->attention = 0; c->key = c->sense = 6; c->asc = 0x29;
        sc_phase(c, 0x0C, 1);
        return;
      }
      switch (c->cdb[0]) {
        case 0x00: break;
        case 0x03: n = 18; break;
        case 0x12: n = 36; break;
        case 0x25: n = 8; break;
        case 0x28: n = ((uint32_t)c->cdb[7] << 8 | c->cdb[8]) * 512u; break;
        case 0x2A:
          ++c->writes_seen;
          if (!c->disk) { c->key = c->sense = 7; c->asc = 0x27; break; }
          sc_phase(c, 0, ((uint32_t)c->cdb[7] << 8 | c->cdb[8]) * 512u + (c->greedy ? 1u : 0u));
          return;
        default: ++c->writes_seen; c->key = c->sense = 5; c->asc = 0x20; break;
      }
      if (n) sc_phase(c, 4, n); else sc_phase(c, 0x0C, 1);
      return;
    case 0x00: if (c->refuse && c->writes_seen % (uint32_t)c->refuse == 0) { c->key = c->sense = 3; c->asc = 0x0C; } sc_phase(c, 0x0C, 1); return;
    case 0x04: sc_phase(c, 0x0C, 1); return;
    case 0x0C: sc_phase(c, 0x1C, 1); return;
    default: c->st = SC_FREE; return;
  }
}
static void sc_run(scsi_card *c)
{
  uint32_t b = sc_chip(c, sc_drive(c)) & ~c->cut;
  int i;
  if (b & SC_RST) { if (c->st != SC_FREE || !c->attention) c->attention = 1; ++c->resets; c->st = SC_FREE; return; }
  switch (c->st) {
    case SC_FREE:
      if (!(b & SC_SEL) || (b & SC_BSY)) return;
      for (i = 0; i < 7; ++i)
        if ((c->drives >> i & 1) && (b >> i & 1)) { c->st = SC_SELECTED; c->id = i; return; }
      return;
    case SC_SELECTED:
      if (b & SC_SEL) return;
      if (b & SC_ATN) sc_phase(c, 0x18, 1); else sc_phase(c, 8, 6);
      return;
    case SC_BYTE:
      if (!(b & SC_ACK)) return;
      if (c->phase == 0x18) c->msg = (uint8_t)b;
      if (c->phase == 0 && !c->lose && sc_lba(c) + c->at / 512 < c->blocks) SC_PUT(c, sc_lba(c), c->at, (uint8_t)b);
      if (c->phase == 8) {
        if (c->at < 10) c->cdb[c->at] = (uint8_t)b;
        if (!c->at) c->n = (b & 0xE0) ? 10 : 6;
      }
      c->st = SC_ACKED;
      return;
    default:
      if (b & SC_ACK) return;
      c->st = SC_BYTE;
      if (++c->at >= c->n) sc_after(c);
      return;
  }
}
/* the 53C400's buffer: a block between it and the drive, when it is its turn */
static void sc_pump(scsi_card *c)
{
  int i;
  if (!c->run || c->no_buf || c->irq) return;
  if (!c->left) return;
  if (c->dma == 1 ? c->have : c->have < 128) return;
  for (i = 0; i < 128; ++i) {
    uint8_t v;
    if (c->st != SC_BYTE || c->phase != (c->dma == 1 ? 4 : 0) || (c->tcr & 7) != c->phase >> 2 || (c->hang_at && c->at >= (uint32_t)c->hang_at)) {
      if (c->st != SC_BYTE || c->phase != (c->dma == 1 ? 4 : 0)) c->irq = 1;   /* another phase */
      return;
    }
    v = c->dma == 1 ? sc_in(c) : c->buf[i];
    if (c->buf_bad && ++c->through % (uint32_t)c->buf_bad == 0) v ^= 0x20;
    if (c->dma == 1) c->buf[i] = v;
    else if (!c->lose && sc_lba(c) + c->at / 512 < c->blocks) SC_PUT(c, sc_lba(c), c->at, v);
    if (++c->at >= c->n) sc_after(c);
  }
  c->have = c->dma == 1 ? 128 : 0;
  if (!--c->left && c->dma == 2) { c->end = c->sent = 1; c->run = 0; }
}
/* 16 bits at the buffer's port: one access for a wide one, two for another (+8, then +9) */
static uint8_t sc_read(scsi_card *c, int off);
static void sc_write(scsi_card *c, int off, uint8_t v);
static uint16_t sc_read16(scsi_card *c, int off)
{
  uint8_t a;
  if (c->wide && off == 8 && c->have >= 2) { a = c->buf[128 - c->have]; --c->have; return (uint16_t)(a | (uint16_t)sc_read(c, -1) << 8); }
  a = sc_read(c, off);
  return (uint16_t)(a | (uint16_t)sc_read(c, off + 1) << 8);
}
static void sc_write16(scsi_card *c, int off, uint16_t v)
{
  if (c->wide && off == 8) { sc_write(c, -1, (uint8_t)v); sc_write(c, -1, (uint8_t)(v >> 8)); return; }
  sc_write(c, off, (uint8_t)v); sc_write(c, off + 1, (uint8_t)(v >> 8));
}
/* a write anywhere, `port` with the 11 address bits of the card */
static void sc_key(scsi_card *c, uint16_t port, uint8_t v)
{
  static const uint8_t key[5] = { 0x59, 0xB9, 0xC5, 0xAE, 0xA6 };
  static const uint16_t base[8] = { 0x220, 0x240, 0x280, 0x2A0, 0x2C0, 0x300, 0x320, 0x340 };
  if (port == 0x779 && v == key[0]) c->key_at = 1;
  else if (port != 0x379) c->key_at = 0;
  else if (c->key_at > 0 && c->key_at < 5) c->key_at = v == key[c->key_at] ? c->key_at + 1 : 0;
  else if (c->key_at == 5) { c->key_at = 0; c->asleep = !(v & 0x80); c->base = base[v & 7]; }
}
/* one access at `off` from the card's base; `off` 0-15 */
static void sc_write(scsi_card *c, int off, uint8_t v)
{
  int r = c->plain400 ? off - 8 : off;
  if (off == (c->plain400 ? 0 : 9)) { c->csr = v & 0x7F; if ((v & 0x80) && c->run && c->drops) c->asleep = 1; if (v & 0x80) c->run = c->have = c->irq = 0; return; }
  if (off == (c->plain400 ? 1 : 10)) {
    c->left = v; c->have = 0;
    if ((c->mode & 2) && c->dma && (c->dma == 1) == !!(c->csr & 0x40)) c->run = 1; else ++c->touched;
    return;
  }
  if (off == (c->plain400 ? 4 : 8) || off == -1) {
    if (!c->run || c->dma != 2 || c->have >= 128) ++c->touched; else c->buf[c->have++] = v;
    if (c->wide && off == 8 && c->have < 128) c->buf[c->have++] = 0xFF;
    return;
  }
  if (r < 0 || r > 7) return;
  if (c->run) { ++c->touched; return; }
  switch (r) {
    case 0: c->odr = v; break;
    case 1: c->icr = v; break;
    case 2: c->mode = v; if (!(v & 2)) c->dma = c->end = c->sent = 0; break;
    case 3: c->tcr = v & 0x0F; break;
    case 5: if ((c->mode & 2) && (c->icr & 1)) c->dma = 2; return;
    case 7: if (c->mode & 2) c->dma = 1; return;
    default: return;
  }
  sc_run(c);
}
static uint8_t sc_read(scsi_card *c, int off)
{
  int r = c->plain400 ? off - 8 : off;
  uint32_t b;
  if (off == (c->plain400 ? 0 : 9)) {
    uint8_t v = (uint8_t)((c->csr & 0x50) | (c->run ? 0 : 0x80));
    sc_pump(c);
    if (!c->run || (c->dma == 1 ? !c->have : c->have >= 128)) v |= 4;
    if (c->dma == 2 && (c->end || (c->run && c->have < 128))) v &= (uint8_t)~4;
    return (uint8_t)(v | (c->irq || c->end || (c->early_irq && c->run && c->dma == 1 && c->left <= 1) ? 1 : 0));
  }
  if (off == (c->plain400 ? 1 : 10)) return c->left;
  if (off == (c->plain400 ? 4 : 8) || off == -1) {
    uint8_t v = 0xFF;
    if (!c->run || c->dma != 1 || !c->have) { if (c->mode & 2) ++c->touched; return 0; }
    v = c->buf[128 - c->have];
    if (c->wide && off == 8 && c->have > 1) --c->have;
    if (!--c->have && !c->left) { c->run = 0; c->end = 1; }
    return v;
  }
  if (r < 0 || r > 7) return 0;
  if (c->run) { ++c->touched; return 0xFF; }
  sc_run(c);
  b = sc_bus(c);
  if (r == 4 && c->tear && !(c->icr & 0x8C)) { --c->tear; return c->torn_rst ? 0x80 : 0x60; }   /* the reset line; BSY and REQ, in no phase */
  if (r == 4 && c->spikes && ++c->looks % (uint32_t)c->spikes == 0) b |= SC_BSY;
  switch (r) {
    case 0: case 6: return (uint8_t)b;
    case 1: return (uint8_t)((c->icr & 0x9F) | (c->mode & 1 ? 0x40 : 0));
    case 2: return c->mode;
    case 3: return (uint8_t)(c->tcr | (c->sent ? 0x80 : 0));
    case 4: return (uint8_t)((b & SC_RST ? 0x80 : 0) | (b & SC_BSY ? 0x40 : 0) | (b & SC_REQ ? 0x20 : 0) | (b & SC_MSG ? 0x10 : 0) |
                             (b & SC_CD ? 8 : 0) | (b & SC_IO ? 4 : 0) | (b & SC_SEL ? 2 : 0) | (b >> 8 & 1));
    case 5: return (uint8_t)((c->end && !c->no_end ? 0x80 : 0) | (b & SC_ATN ? 2 : 0) | (b & SC_ACK ? 1 : 0));
    case 7: return 0;
    default: return 0;
  }
}
#endif
