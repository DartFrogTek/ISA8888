/* SPDX-License-Identifier: MIT */
/* A hard disk on a SCSI card, by sectors: see isa8888_scsi_disk.h. */
#include "isa8888_scsi_disk.h"
#include <string.h>

#define SD_BOTH (ISA8888_SCSI_FAST_READ | ISA8888_SCSI_FAST_WRITE)
#define SD_TRIES 6
/* A disk that lost its way in a transfer can hold the bus through several resets (2026-12-29, a
   BlueSCSI on DOS: more than 7 s).  Its firmware has a watchdog for that, so it gets this long. */
#define SD_BUSY_US 40000000ul

#define SD_LOST 10       /* a chip that is off the ISA bus is woken this often, a second apart */

#define SD_BUF_FAULTS 8 /* in all; twice in one command is enough too */

static void sd_pause(isa8888_scsi_disk *d, uint32_t ms)
{
  const isa8888_backend *be = d->s.be;
  uint64_t t;
  if (be->sleep_ms) { be->sleep_ms(be->ctx, ms); return; }
  if (!be->now_us) return;
  t = be->now_us(be->ctx) + ms * 1000ul;
  while (be->now_us(be->ctx) < t) { }
}

static int sd_gone(isa8888_scsi_disk *d, const char *why)
{
  d->gone = 1;
  d->why = why;
  ++d->n_failed;
  return -1;
}

/* 0 = the chip is there with its bus reset, 1 = no chip, -1 = an access failed */
static int sd_chip(isa8888_scsi_disk *d, const isa8888_backend *be)
{
  int rc = isa8888_scsi_open(&d->s, be, d->port);
  if (rc == 1 && d->wake) {
    if (isa8888_scsi_wake(be, d->wake, d->p379, d->isa, d->port) < 0) return -1;
    ++d->n_woken;
    rc = isa8888_scsi_open(&d->s, be, d->port);
  }
  if (rc) return rc;
  return isa8888_scsi_reset(&d->s) != 0 ? -1 : 0;
}

/* After a fault in the chip's buffer, which can take a DTC436 off the bus.  As sd_chip(). */
static int sd_again(isa8888_scsi_disk *d)
{
  const isa8888_scsi was = d->s;
  const int rc = sd_chip(d, was.be);
  if (rc) { d->s = was; return rc; }      /* its registers are still the ones to try */
  d->s.how = was.how;
  d->s.no_end = was.no_end;
  d->s.unsure = was.unsure;
  return 0;
}

/* Does the chip answer?  One that is off the ISA bus reads FFh everywhere, also in its status,
   where that is "busy". */
static int sd_answers(isa8888_scsi_disk *d)
{
  uint8_t v = 0xFF;
  int i;
  for (i = 0; i < 16 && v == 0xFF; ++i)
    if (d->s.be->port_read(d->s.be->ctx, (uint16_t)(d->port + i), &v) != 0) return -1;
  return v != 0xFF;
}

/* One command until the disk has done it.  `data`: `in` or `out` is not NULL. */
static int sd_cmd(isa8888_scsi_disk *d, int id, const uint8_t *cdb, int n, uint8_t *in, const uint8_t *out, uint32_t len, int fast)
{
  static const uint8_t ask[6] = { 3, 0, 0, 0, 18, 0 };
  const int bit = out ? ISA8888_SCSI_FAST_WRITE : ISA8888_SCSI_FAST_READ;
  uint8_t st, sense[18];
  uint32_t got;
  int turn, rc, was, lost = 0, faults = 0;
  uint64_t held = 0, now;

  if (d->gone) return -1;
  for (turn = 0; turn < SD_TRIES; ++turn) {
    if (turn) ++d->n_again;
    was = d->fast & fast & bit;
    d->s.fast = was;
    st = 0xFF;
    rc = out ? isa8888_scsi_write(&d->s, id, cdb, n, out, len, &got, &st) : isa8888_scsi_cmd(&d->s, id, cdb, n, in, len, &got, &st);
    d->s.fast = 0;
    if (rc < 0) return sd_gone(d, "a card access failed");
    if (rc == 0 && st == 0) {
      if (got == len || cdb[0] == 0x12) return 0;
      d->why = "the disk sent less than it should";
      return 1;
    }
    d->cmd = cdb[0];
    if (rc == 2) {                          /* the bus has been reset */
      d->why = d->s.why;
      if (d->s.bus_busy && d->s.be->now_us) {
        now = d->s.be->now_us(d->s.be->ctx);
        if (!held) held = now | 1u;
        if (now > held && now - held >= SD_BUSY_US) return 1;
        if (!turn) ++d->n_again;
        --turn;                             /* it did not see this command: not a try */
        rc = sd_answers(d);
        if (rc == 0) {
          if (!lost++) ++d->n_lost;
          rc = sd_again(d);
          if (rc > 0 && lost == SD_LOST) return sd_gone(d, "the SCSI chip fell off the ISA bus and does not come back");
        }
        if (rc < 0) return sd_gone(d, "a card access failed");
        continue;
      }
      if (was && (d->s.buffer_fault || ++d->bus_faults > 8)) {
        if (!d->s.buffer_fault || faults++ || --d->buf_left < 0) d->fast &= ~bit;
        if (sd_again(d) != 0) return sd_gone(d, "the SCSI chip does not come back after a fault");
      }
    } else if (rc == 1) {
      d->why = "no disk answers at that ID";
      if (turn) return 1;
    } else if (st == 2) {
      memset(sense, 0, sizeof sense);
      rc = isa8888_scsi_cmd(&d->s, id, ask, 6, sense, 18, &got, &st);
      if (rc < 0) return sd_gone(d, "a card access failed");
      if (rc) continue;
      d->key = (uint8_t)(sense[2] & 15);
      d->asc = sense[12];
      d->ascq = sense[13];
      if (d->key == 6) continue;            /* "I was reset", "the disk was changed" */
      if (d->key == 2 && d->asc == 4) { d->why = "the disk is not ready"; sd_pause(d, 300); continue; }
      d->why = d->key == 7 ? "the disk is write-protected" : "the disk reports an error";
      /* medium, hardware, aborted: a BlueSCSI says 3/0C/02 after one bad transfer to its SD card
         and takes the same sectors a moment later (2026-12-27) */
      if ((d->key != 3 && d->key != 4 && d->key != 0x0B) || turn > 3) return 1;
      ++d->n_refused;
      sd_pause(d, 50ul << turn);
    } else {
      d->why = "the disk is busy";
      sd_pause(d, 20);
    }
  }
  return 1;
}

static int sd_blocks(isa8888_scsi_disk *d, uint32_t lba, unsigned n, uint8_t *in, const uint8_t *out, int fast)
{
  uint8_t c[10];
  c[0] = (uint8_t)(out ? 0x2A : 0x28);
  c[1] = c[6] = c[9] = 0;
  c[2] = (uint8_t)(lba >> 24); c[3] = (uint8_t)(lba >> 16); c[4] = (uint8_t)(lba >> 8); c[5] = (uint8_t)lba;
  c[7] = (uint8_t)(n >> 8); c[8] = (uint8_t)n;
  return sd_cmd(d, d->id, c, 10, in, out, n * 512ul, fast);
}

static int sd_not_there(isa8888_scsi_disk *d, int rc, const char *why)
{
  if (rc < 0) { d->gone = 1; d->why = "a card access failed"; return -1; }
  if (why) d->why = why;
  return 1;
}

int isa8888_scsi_disk_open(isa8888_scsi_disk *d, const isa8888_backend *be, uint16_t port, uint16_t wake, uint16_t p379,
                           uint16_t isa_port, int want, int fast)
{
  static const uint8_t inq[6] = { 0x12, 0, 0, 0, 36, 0 }, tur[6] = { 0 }, cap[10] = { 0x25 };
  static const uint8_t way[4] = { 0, ISA8888_SCSI_RESET_FIRST, ISA8888_SCSI_BYTES, ISA8888_SCSI_BYTES | ISA8888_SCSI_RESET_FIRST };
  const unsigned half = ISA8888_SD_LINE / 2u, m = half * 512u;
  uint8_t *b = d->buf;
  int id, rc, w, i;
  memset(d, 0, sizeof *d);
  d->port = port;
  d->wake = wake;
  d->p379 = p379;
  d->isa = isa_port;
  rc = sd_chip(d, be);
  if (rc) return sd_not_there(d, rc, "no SCSI card answers");
  for (id = want < 0 ? 0 : want; id < 7; ++id) {
    rc = sd_cmd(d, id, inq, 6, b, NULL, 36, 0);
    if (rc < 0) return -1;
    if (!rc && b[0] == 0) break;            /* a disk, and it is there */
    if (want >= 0) id = 6;
  }
  if (id >= 7) return sd_not_there(d, 0, want < 0 ? "no disk answers at any SCSI ID" : "no disk answers at that SCSI ID");
  d->id = id;
  for (i = 24; i && (b[8 + i - 1] == ' ' || !b[8 + i - 1]); --i) { }
  while (i--) d->name[i] = (char)(b[8 + i] >= 32 && b[8 + i] < 127 ? b[8 + i] : '.');
  if ((rc = sd_cmd(d, id, tur, 6, b, NULL, 0, 0)) != 0 || (rc = sd_cmd(d, id, cap, 10, b, NULL, 8, 0)) != 0) return sd_not_there(d, rc, NULL);
  if (b[4] || b[5] || b[6] != 2 || b[7]) return sd_not_there(d, 0, "the disk does not have 512-byte sectors");
  d->total = ((uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]) + 1u;
  if (d->total < 2048u) return sd_not_there(d, 0, "the disk is too small, or too big");
  if (!fast) return 0;
  /* the first sectors by hand, then through the buffer in each way there is */
  if ((rc = sd_blocks(d, 0, half, b, NULL, 0)) != 0) return sd_not_there(d, rc, NULL);
  for (w = be->port_read16 && be->port_write16 ? 0 : 2; w < 4; ++w) {
    d->fast = SD_BOTH;
    d->s.how = way[w];
    memset(b + m, 0xA5, m);
    rc = sd_blocks(d, 0, half, b + m, NULL, ISA8888_SCSI_FAST_READ);
    if (rc < 0) return -1;
    if (!rc && (d->fast & ISA8888_SCSI_FAST_READ) && !memcmp(b, b + m, m)) break;
    d->fast = 0;
  }
  d->bus_faults = 0;
  d->buf_left = SD_BUF_FAULTS;            /* it has worked: one fault later is no proof against it */
  return 0;
}

int isa8888_scsi_disk_read(isa8888_scsi_disk *d, uint32_t lba, unsigned n, uint8_t *to)
{
  int rc;
  unsigned m;
  if (d->gone) return -1;
  if (lba >= d->total || n > d->total - lba) { d->why = "a sector behind the end of the disk"; return 1; }
  while (n) {
    if (lba - d->line < d->n_line) {
      m = d->n_line - (unsigned)(lba - d->line);
      if (m > n) m = n;
      memcpy(to, d->buf + (unsigned)(lba - d->line) * 512u, m * 512u);
      d->n_cached += m;
    } else if (n < ISA8888_SD_LINE && (d->fast & ISA8888_SCSI_FAST_READ)) {
      m = d->total - lba < ISA8888_SD_LINE ? (unsigned)(d->total - lba) : ISA8888_SD_LINE;
      d->n_line = 0;
      rc = sd_blocks(d, lba, m, d->buf, NULL, ISA8888_SCSI_FAST_READ);
      if (rc) { if (rc > 0) ++d->n_failed; return rc; }
      d->line = lba;
      d->n_line = m;
      d->n_read += m;
      d->n_cached -= n < m ? n : m;         /* counted where they are copied */
      continue;
    } else {
      m = n > ISA8888_SD_MAX ? ISA8888_SD_MAX : n;
      rc = sd_blocks(d, lba, m, to, NULL, ISA8888_SCSI_FAST_READ);
      if (rc) { if (rc > 0) ++d->n_failed; return rc; }
      d->n_read += m;
    }
    lba += m;
    to += m * 512u;
    n -= m;
  }
  return 0;
}

int isa8888_scsi_disk_write(isa8888_scsi_disk *d, uint32_t lba, unsigned n, const uint8_t *from)
{
  unsigned m;
  int rc, turn, good;
  if (d->gone) return -1;
  if (lba >= d->total || n > d->total - lba) { d->why = "a sector behind the end of the disk"; return 1; }
  while (n) {
    m = n > ISA8888_SD_LINE ? ISA8888_SD_LINE : n;
    d->n_line = 0;
    good = 0;
    for (turn = 0; turn < 3 && !good; ++turn) {
      if ((rc = sd_blocks(d, lba, m, NULL, from, turn ? 0 : ISA8888_SCSI_FAST_WRITE)) != 0 ||
          (rc = sd_blocks(d, lba, m, d->buf, NULL, turn ? 0 : ISA8888_SCSI_FAST_READ)) != 0) {
        if (rc > 0) ++d->n_failed;
        return rc;
      }
      good = !memcmp(d->buf, from, m * 512u);
      if (good) break;
      d->n_rewritten += m;
      /* was it the way back? */
      if ((rc = sd_blocks(d, lba, m, d->buf, NULL, 0)) != 0) { if (rc > 0) ++d->n_failed; return rc; }
      good = !memcmp(d->buf, from, m * 512u);
      d->fast &= good ? ~ISA8888_SCSI_FAST_READ : ~ISA8888_SCSI_FAST_WRITE;
    }
    if (!good) { ++d->n_failed; d->why = "the disk does not keep what is written"; return 1; }
    d->line = lba;
    d->n_line = m;
    d->n_written += m;
    lba += m;
    from += m * 512u;
    n -= m;
  }
  return 0;
}

static uint32_t sd_get32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }

int isa8888_scsi_disk_partition(const uint8_t *mbr, uint32_t *first, uint32_t *size, uint8_t *type)
{
  int i;
  *first = *size = 0;
  *type = 0;
  if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;
  /* a boot sector: a jump, 512-byte sectors, 1 or 2 file tables, a hard disk's media byte */
  if ((mbr[0] == 0xEB || mbr[0] == 0xE9) && !mbr[11] && mbr[12] == 2 && (mbr[16] == 1 || mbr[16] == 2) && mbr[21] == 0xF8) return 2;
  for (i = 0; i < 4; ++i) {
    const uint8_t *p = mbr + 446 + 16 * i;
    uint8_t t = p[4];
    if (!t) continue;
    if (!*type) *type = t;                  /* what is there, for a message */
    if (t != 1 && t != 4 && t != 6 && t != 0x0E) continue;
    *type = t;
    *first = sd_get32(p + 8);
    *size = sd_get32(p + 12);
    if (*first && *size) return 1;
  }
  return 0;
}
