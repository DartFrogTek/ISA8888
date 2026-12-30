/* SPDX-License-Identifier: MIT */
/* A hard disk on an IDE port, by sectors: see isa8888_ide_disk.h. */
#include "isa8888_ide_disk.h"
#include <string.h>

#define IK_TRIES 4

static int ik_gone(isa8888_ide_disk *d, const char *why)
{
  d->gone = 1;
  d->why = why;
  d->key = 2;
  ++d->n_failed;
  return -1;
}

/* One command until the drive has done it: `in` or `out` is not NULL. */
static int ik_blocks(isa8888_ide_disk *d, uint32_t lba, unsigned n, uint8_t *in, const uint8_t *out)
{
  int turn, rc;
  if (d->gone) return -1;
  for (turn = 0; turn < IK_TRIES; ++turn) {
    if (turn) {
      const isa8888_backend *be = d->s.be;
      ++d->n_again;
      /* resets both drives; a sleeping or confused one is ready after it */
      rc = isa8888_ide_open(&d->s, be, d->s.cmd, d->s.ctl);
      if (rc < 0) return ik_gone(d, "a card access failed");
      if (rc) return ik_gone(d, "the drive does not answer any more");
    }
    rc = out ? isa8888_ide_write(&d->s, d->id, &d->drive, lba, n, out) : isa8888_ide_read(&d->s, d->id, &d->drive, lba, n, in);
    if (rc < 0) return ik_gone(d, "a card access failed");
    if (!rc) return 0;
    d->why = d->s.why;
    d->status = d->s.status;
    d->error = d->s.error;
    d->key = 3;
    if (out && (d->status & 1u) && (d->error & 0x40u)) { d->key = 7; d->why = "the disk is write-protected"; }
  }
  return 1;
}

int isa8888_ide_disk_open(isa8888_ide_disk *d, const isa8888_backend *be, uint16_t cmd, uint16_t ctl, int want)
{
  int u, rc;
  const char *why = NULL;
  memset(d, 0, sizeof *d);
  d->key = 2;
  rc = isa8888_ide_open(&d->s, be, cmd, ctl);
  if (rc < 0) return ik_gone(d, "a card access failed");
  if (rc) { d->why = d->s.why ? d->s.why : "no drive answers at the IDE port"; return 1; }
  for (u = want > 0; u < 2 && (want < 0 || u == want); ++u) {
    rc = isa8888_ide_identify(&d->s, u, &d->drive);
    if (rc < 0) return ik_gone(d, "a card access failed");
    if (rc == ISA8888_IDE_8BIT) { d->why = "only 8 of the 16 data lines arrive: the card needs a 16-bit slot"; return 1; }
    if (rc == ISA8888_IDE_ERROR) { why = d->s.why; continue; }
    if (rc) continue;
    if (d->drive.packet) { why = "it is a CD drive, not a hard disk"; continue; }
    if (d->drive.sectors < 2048u) { why = "the disk is too small"; continue; }
    d->id = u;
    d->total = d->drive.sectors;
    memcpy(d->name, d->drive.model, sizeof d->name - 1u);
    d->key = 0;
    return 0;
  }
  d->why = why ? why : "no hard disk answers there";
  return 1;
}

int isa8888_ide_disk_read(isa8888_ide_disk *d, uint32_t lba, unsigned n, uint8_t *to)
{
  int rc;
  unsigned m;
  if (d->gone) return -1;
  if (lba >= d->total || n > d->total - lba) { d->why = "a sector behind the end of the disk"; d->key = 3; return 1; }
  while (n) {
    if (lba - d->line < d->n_line) {
      m = d->n_line - (unsigned)(lba - d->line);
      if (m > n) m = n;
      memcpy(to, d->buf + (unsigned)(lba - d->line) * 512u, m * 512u);
      d->n_cached += m;
    } else if (n < ISA8888_ID_LINE) {
      m = d->total - lba < ISA8888_ID_LINE ? (unsigned)(d->total - lba) : ISA8888_ID_LINE;
      d->n_line = 0;
      rc = ik_blocks(d, lba, m, d->buf, NULL);
      if (rc > 0 && m > n) {               /* a bad sector behind the ones asked for is not theirs */
        m = n;
        rc = ik_blocks(d, lba, m, d->buf, NULL);
      }
      if (rc) { if (rc > 0) ++d->n_failed; return rc; }
      d->line = lba;
      d->n_line = m;
      d->n_read += m;
      d->n_cached -= n < m ? n : m;        /* counted where they are copied */
      continue;
    } else {
      m = n > ISA8888_ID_MAX ? ISA8888_ID_MAX : n;
      rc = ik_blocks(d, lba, m, to, NULL);
      if (rc) { if (rc > 0) ++d->n_failed; return rc; }
      d->n_read += m;
    }
    lba += m;
    to += m * 512u;
    n -= m;
  }
  return 0;
}

int isa8888_ide_disk_write(isa8888_ide_disk *d, uint32_t lba, unsigned n, const uint8_t *from)
{
  unsigned m;
  int rc, turn;
  if (d->gone) return -1;
  if (lba >= d->total || n > d->total - lba) { d->why = "a sector behind the end of the disk"; d->key = 3; return 1; }
  while (n) {
    m = n > ISA8888_ID_LINE ? ISA8888_ID_LINE : n;
    d->n_line = 0;
    for (turn = 0;; ++turn) {
      if ((rc = ik_blocks(d, lba, m, NULL, from)) != 0 || (rc = ik_blocks(d, lba, m, d->buf, NULL)) != 0) {
        if (rc > 0) ++d->n_failed;
        return rc;
      }
      if (!memcmp(d->buf, from, m * 512u)) break;
      if (turn == 2) { ++d->n_failed; d->key = 3; d->why = "the disk does not keep what is written"; return 1; }
      d->n_rewritten += m;
    }
    d->line = lba;
    d->n_line = m;
    d->n_written += m;
    lba += m;
    from += m * 512u;
    n -= m;
  }
  return 0;
}
