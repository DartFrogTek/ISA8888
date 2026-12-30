/* SPDX-License-Identifier: MIT */
/* A made-up IDE port with up to two drives (hard disk or CD), for tests.  `lines8`:
   the slot has 8 data lines, so a 16-bit access is two byte accesses.  With `blocks` the first
   drive is a hard disk that keeps what is written: IC_GET and IC_PUT, `disk` unless defined. */
#ifndef IDE_CARD_H
#define IDE_CARD_H
#include <stdint.h>
#include <string.h>

#ifndef IC_GET
#define IC_GET(c, lba, at) ((c)->disk[(lba) * 512ul + (at)])
#define IC_PUT(c, lba, at, v) ((c)->disk[(lba) * 512ul + (at)] = (v))
#endif

typedef struct ide_card {
  int kind[2];              /* 0 = no drive, 1 = hard disk with LBA, 2 = without, 3 = CD drive */
  int lines8;
  int bad_lba;              /* reading this sector is an error (0 = none) */
  int stuck;                /* stays busy after a command */
  int spin;                 /* status reads until a command is done */
  uint8_t *disk;
  uint32_t blocks;          /* sectors of it, 0 = made-up contents, no writing */
  int fail;                 /* so many of the next reads and writes end in an error */
  int late;                 /* ... after this many sectors */
  int flip;                 /* so many of the next sectors written keep a wrong byte */
  int protect, no_flush;
  /* state */
  uint8_t r[8], ctl, status, error, sense;
  int unit, busy, pack, words, left;
  uint8_t buf[2048], cdb[12];
  uint32_t lba, resets, writes_seen, irq_on, n_written, flushes;
  int out, done;
} ide_card;

static uint8_t ide_byte(uint32_t lba, uint32_t i) { return !lba && i == 510 ? 0x55 : !lba && i == 511 ? 0xAA : (uint8_t)(i * 7 + lba * 13 + (i >> 8)); }
static void ide_put16(ide_card *c, int w, unsigned v) { c->buf[2 * w] = (uint8_t)v; c->buf[2 * w + 1] = (uint8_t)(v >> 8); }
static void ide_text(ide_card *c, int w, int n, const char *s)
{
  int i;
  for (i = 0; i < n; ++i) c->buf[2 * w + (i ^ 1)] = (uint8_t)(*s ? *s++ : ' ');
}
static void ide_sign(ide_card *c)
{
  int cd = c->kind[c->unit] == 3;
  c->r[2] = c->r[3] = 1; c->r[4] = cd ? 0x14 : 0; c->r[5] = cd ? 0xEB : 0;
}
static void ide_err(ide_card *c, uint8_t e) { c->status = 0x51; c->error = e; c->words = 0; c->left = 0; }
static void ide_sector(ide_card *c)
{
  int i;
  if (c->fail > 0 && c->done >= c->late) { --c->fail; ide_err(c, 0x10); return; }
  ++c->done;
  if (c->bad_lba && c->lba == (uint32_t)c->bad_lba) { ide_err(c, 0x40); return; }
  for (i = 0; i < 512; ++i) c->buf[i] = c->blocks ? IC_GET(c, c->lba, (uint32_t)i) : ide_byte(c->lba, (uint32_t)i);
  c->words = 256; c->pack = 0; c->status = 0x58; ++c->lba; --c->left;
}
static void ide_kept(ide_card *c)        /* 512 bytes have come */
{
  int i;
  c->status = 0x50;
  if (c->fail > 0 && c->done >= c->late) { --c->fail; ide_err(c, 0x10); c->out = 0; return; }
  ++c->done;
  for (i = 0; i < 512; ++i) IC_PUT(c, c->lba, (uint32_t)i, (uint8_t)(c->buf[i] ^ (i == 300 && c->flip > 0 ? 0x10 : 0)));
  if (c->flip > 0) --c->flip;
  ++c->n_written; ++c->lba;
  if (--c->left > 0) { c->words = 256; c->status = 0x58; } else c->out = 0;
}
static void ide_cd(ide_card *c)          /* after a packet: 2 KB at a time */
{
  static const char inq[37] = "\5\200\0\41\37\0\0\0MATSHITACD-ROM CR-585   ZS18";
  uint32_t i, n = 0;
  const uint32_t lba = (uint32_t)c->cdb[2] << 24 | (uint32_t)c->cdb[3] << 16 | (uint32_t)c->cdb[4] << 8 | c->cdb[5];
  memset(c->buf, 0, sizeof(c->buf));
  switch (c->cdb[0]) {
    case 0x00: if (c->sense) { ide_err(c, (uint8_t)(c->sense << 4)); c->r[2] = 3; return; } break;
    case 0x03: n = 18; c->buf[0] = 0x70; c->buf[2] = c->sense; c->buf[7] = 10; c->buf[12] = 0x29; c->sense = 0; break;
    case 0x12: n = 36; memcpy(c->buf, inq, 36); break;
    case 0x25: n = 8; c->buf[2] = 4; c->buf[3] = 0xFF; c->buf[6] = 8; break;
    case 0x28:
      if (!c->left && !c->lba) { c->left = c->cdb[7] << 8 | c->cdb[8]; c->lba = lba; }
      if (c->left > 0) { for (i = 0; i < 2048; ++i) c->buf[i] = ide_byte(c->lba, i); n = 2048; ++c->lba; --c->left; }
      else c->lba = 0;
      break;
    default: ++c->writes_seen; c->sense = 5; ide_err(c, 0x50); return;
  }
  c->pack = 2; c->words = (int)(n / 2);
  c->r[4] = (uint8_t)n; c->r[5] = (uint8_t)(n >> 8);
  c->r[2] = n ? 2 : 3;
  c->status = n ? 0x58 : 0x50;
}
static void ide_command(ide_card *c, uint8_t v)
{
  int k = c->kind[c->unit];
  if (!k) return;
  c->busy = c->stuck ? 0x7FFFFFFF : c->spin;
  c->error = 0; c->left = 0; c->pack = 0; c->out = 0; c->done = 0;
  if ((v == 0xEC && k != 3) || (v == 0xA1 && k == 3)) {
    memset(c->buf, 0, 512);
    ide_put16(c, 0, k == 3 ? 0x8580 : 0x0040);
    ide_put16(c, 1, 1000); ide_put16(c, 3, 16); ide_put16(c, 6, 63);
    ide_text(c, 23, 8, "1.05"); ide_text(c, 27, 40, k == 3 ? "MATSHITA CR-585" : "QUANTUM FIREBALL ST3.2A");
    if (k == 1) { ide_put16(c, 49, 0x200); ide_put16(c, 60, c->blocks ? c->blocks & 0xFFFFu : 0x9000); ide_put16(c, 61, c->blocks ? c->blocks >> 16 : 0x5F); }
    c->words = 256; c->status = 0x58;
  } else if (v == 0xE7 && c->blocks && !c->no_flush) { ++c->flushes; c->status = 0x50;
  } else if ((v == 0x20 || (v == 0x30 && c->blocks)) && k != 3) {
    if (c->r[6] & 0x40) c->lba = (uint32_t)(c->r[6] & 15) << 24 | (uint32_t)c->r[5] << 16 | (uint32_t)c->r[4] << 8 | c->r[3];
    else c->lba = (((uint32_t)c->r[5] << 8 | c->r[4]) * 16u + (c->r[6] & 15u)) * 63u + c->r[3] - 1u;
    c->left = c->r[2] ? c->r[2] : 256;
    if ((c->r[6] & 0x40) && k == 2) ide_err(c, 4);
    else if (c->blocks && c->lba + (uint32_t)c->left > c->blocks) ide_err(c, 0x10);
    else if (v == 0x20) ide_sector(c);
    else if (c->protect) ide_err(c, 0x44);
    else { c->out = 1; c->words = 256; c->status = 0x58; }
  } else if (v == 0xA0 && k == 3) { c->pack = 1; c->words = 6; c->lba = 0; c->status = 0x58; c->r[2] = 1; }
  else {
    if (v == 0x30 || v == 0xC5 || v == 0xCA) ++c->writes_seen;
    if (k == 3) ide_sign(c);
    ide_err(c, 4);
  }
}
/* reg 0-7, or 8 = the control port */
static uint8_t ide_rd(ide_card *c, int reg)
{
  if (!c->kind[0] && !c->kind[1]) return 0xFF;
  if (reg == 7 || reg == 8) {
    if (!c->kind[c->unit]) return 0;
    if (c->busy > 0) { --c->busy; return 0x80; }
    return c->status;
  }
  if (c->busy > 0) { --c->busy; return 0x80; }
  if (reg == 1) return c->error;
  if (reg) return c->r[reg];
  return 0xFF;               /* one byte of the data port: not used */
}
static uint16_t ide_rd16(ide_card *c)
{
  int at;
  uint16_t v;
  if ((!c->kind[0] && !c->kind[1]) || c->busy > 0 || c->words <= 0 || c->pack == 1 || c->out) return 0xFFFF;
  at = (c->pack == 2 ? (c->r[4] | c->r[5] << 8) / 2 : 256) - c->words;
  v = (uint16_t)(c->buf[2 * at] | c->buf[2 * at + 1] << 8);
  if (c->lines8) v = (uint16_t)((v & 0xFF) | c->error << 8);
  if (--c->words == 0) {
    c->status = 0x50;
    if (c->pack == 2) { if (c->cdb[0] == 0x28) ide_cd(c); else c->r[2] = 3; }
    else if (c->left > 0) { ide_sector(c); c->busy = c->spin; }
  }
  return v;
}
static void ide_wr(ide_card *c, int reg, uint8_t v)
{
  if (!c->kind[0] && !c->kind[1]) return;
  if (reg == 8) {
    if ((v & 4) && !(c->ctl & 4)) { ++c->resets; c->unit = 0; c->words = 0; c->left = 0; c->out = 0; c->busy = c->spin; c->error = 1; ide_sign(c); c->status = c->kind[0] == 3 ? 0 : 0x50; c->sense = 6; }
    c->ctl = v;
    return;
  }
  if (c->busy > 0) return;
  if (reg == 7) { if (!(c->ctl & 2)) ++c->irq_on; ide_command(c, v); return; }
  if (reg == 6) {
    int u = v >> 4 & 1;
    if (u != c->unit) { c->unit = u; if (c->kind[u] == 3) ide_sign(c); if (c->status != 0x50) c->status = c->kind[u] == 3 ? 0 : 0x50; }
  }
  c->r[reg] = v;
}
static void ide_wr16(ide_card *c, uint16_t v)
{
  int at = 6 - c->words;
  if (c->out && c->busy <= 0 && c->words > 0) {
    at = 256 - c->words;
    c->buf[2 * at] = (uint8_t)v; c->buf[2 * at + 1] = (uint8_t)(v >> 8);
    if (--c->words == 0) { ide_kept(c); c->busy = c->spin; }
    return;
  }
  if (c->busy > 0 || c->pack != 1 || c->words <= 0) { ++c->writes_seen; return; }
  c->cdb[2 * at] = (uint8_t)v; c->cdb[2 * at + 1] = (uint8_t)(v >> 8);
  if (--c->words == 0) { c->left = 0; c->lba = 0; ide_cd(c); c->busy = c->spin; }
}
#endif
