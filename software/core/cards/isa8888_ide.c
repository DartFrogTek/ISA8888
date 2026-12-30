/* SPDX-License-Identifier: MIT */
/* IDE behind the IT8888: see isa8888_ide.h. */
#include "isa8888_ide.h"
#include <string.h>

#define ID_R_DATA 0
#define ID_R_ERROR 1       /* write: features */
#define ID_R_COUNT 2
#define ID_R_LOW 3
#define ID_R_MID 4
#define ID_R_HIGH 5
#define ID_R_DRIVE 6
#define ID_R_STATUS 7      /* write: command */
#define ID_ST_BSY 0x80
#define ID_ST_DRQ 0x08
#define ID_ST_ERR 0x01     /* and a drive fault, 20h */
#define ID_ST_DF  0x20
#define ID_CTL_OFF 0x02    /* no interrupt */
#define ID_CTL_RESET 0x04
#define ID_LONG_US 31000000ul   /* a drive that starts to turn */
#define ID_CMD_US  10000000ul

static uint8_t id_get(isa8888_ide *s, uint16_t port)
{
  uint8_t v = 0xFF;
  if (!s->failed && s->be->port_read(s->be->ctx, port, &v) != 0) s->failed = 1;
  return s->failed ? 0xFF : v;
}
static uint8_t id_rd(isa8888_ide *s, int reg) { return id_get(s, (uint16_t)(s->cmd + reg)); }
/* a write, then a read of the control port's status: about the 400 ns that a drive wants, and rule 6 */
static void id_put(isa8888_ide *s, uint16_t port, uint8_t v)
{
  if (!s->failed && s->be->port_write(s->be->ctx, port, v) != 0) s->failed = 1;
  (void)id_get(s, s->ctl);
}
static void id_wr(isa8888_ide *s, int reg, uint8_t v) { id_put(s, (uint16_t)(s->cmd + reg), v); }
static void id_wait_ms(isa8888_ide *s, uint32_t ms)
{
  uint64_t t;
  if (s->failed) return;
  if (s->be->sleep_ms) { s->be->sleep_ms(s->be->ctx, ms); return; }
  if (!s->be->now_us) return;
  t = s->be->now_us(s->be->ctx) + ms * 1000ul;
  while (s->be->now_us(s->be->ctx) < t) { }
}
/* 1 = not busy (s->status) */
static int id_ready(isa8888_ide *s, uint32_t us)
{
  uint64_t t = s->be->now_us ? s->be->now_us(s->be->ctx) + us : 0;
  uint32_t n = 0;
  for (;;) {
    int late = s->be->now_us ? s->be->now_us(s->be->ctx) >= t : ++n > us;
    s->status = id_rd(s, ID_R_STATUS);
    if (s->failed) return 0;
    if (!(s->status & ID_ST_BSY)) return 1;
    if (late) return 0;
  }
}
static int id_words(isa8888_ide *s, uint8_t *buf, uint32_t n)   /* n words; buf NULL = away with them */
{
  uint32_t i;
  uint16_t w;
  for (i = 0; i < n; ++i) {
    if (s->failed || s->be->port_read16(s->be->ctx, s->cmd, &w) != 0) { s->failed = 1; return -1; }
    if (buf) { buf[2 * i] = (uint8_t)(w & 0xFFu); buf[2 * i + 1] = (uint8_t)(w >> 8); }
  }
  return 0;
}
static int id_fail(isa8888_ide *s, const char *why)
{
  if (s->failed) return -1;
  s->why = why;
  s->error = id_rd(s, ID_R_ERROR);
  return s->failed ? -1 : ISA8888_IDE_ERROR;
}
static int id_reset(isa8888_ide *s)
{
  id_put(s, s->ctl, ID_CTL_OFF | ID_CTL_RESET);
  id_wait_ms(s, 1);
  id_put(s, s->ctl, ID_CTL_OFF);
  id_wait_ms(s, 5);
  return s->failed ? -1 : 0;
}
static void id_select(isa8888_ide *s, int unit, uint8_t more)
{
  id_wr(s, ID_R_DRIVE, (uint8_t)(0xA0 | (unit ? 0x10 : 0) | more));
  (void)id_get(s, s->ctl);
}

int isa8888_ide_open(isa8888_ide *s, const isa8888_backend *be, uint16_t cmd, uint16_t ctl)
{
  static const uint8_t t[2] = { 0x55, 0xAA };
  int unit, i, there = 0;
  memset(s, 0, sizeof(*s));
  s->be = be;
  s->cmd = cmd;
  s->ctl = ctl;
  if (!be->port_read16 || !be->port_write16) { s->why = "no 16-bit port access"; return ISA8888_IDE_ERROR; }
  id_put(s, ctl, ID_CTL_OFF);
  for (unit = 0; unit < 2 && !there; ++unit) {
    id_select(s, unit, 0);
    if (id_rd(s, ID_R_STATUS) == 0xFF && id_rd(s, ID_R_MID) == 0xFF && id_rd(s, ID_R_DRIVE) == 0xFF) continue;
    /* a drive that still starts to turn takes nothing */
    if (!id_ready(s, ID_LONG_US)) { if (s->failed) return -1; continue; }
    for (there = 1, i = 0; i < 2; ++i) {
      id_wr(s, ID_R_LOW, t[i]);
      id_wr(s, ID_R_MID, t[1 - i]);
      if (id_rd(s, ID_R_LOW) != t[i] || id_rd(s, ID_R_MID) != t[1 - i]) there = 0;
    }
  }
  if (s->failed) return -1;
  if (!there) return ISA8888_IDE_NONE;
  if (id_reset(s) != 0) return -1;
  /* a busy drive takes no register, not even the choice of the other drive */
  for (unit = 1; unit >= 0; --unit) {
    const uint64_t end = be->now_us ? be->now_us(be->ctx) + ID_LONG_US : 0;
    uint32_t n = 0;
    uint8_t v;
    do {
      id_select(s, unit, 0);
      v = id_rd(s, ID_R_DRIVE);
    } while (!s->failed && v != 0xFF && (v & 0x10) != (unit ? 0x10 : 0) && (be->now_us ? be->now_us(be->ctx) < end : ++n < ID_LONG_US));
    (void)id_ready(s, ID_LONG_US);
  }
  return s->failed ? -1 : ISA8888_IDE_OK;
}

/* Sends `cmd` and waits for its data.  0 = there is some */
static int id_command(isa8888_ide *s, uint8_t cmd)
{
  id_wr(s, ID_R_STATUS, cmd);
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  if (s->status & (ID_ST_ERR | ID_ST_DF)) return id_fail(s, "the drive reports an error");
  if (!(s->status & ID_ST_DRQ)) return id_fail(s, "the drive gives no data");
  return 0;
}
static void id_text(char *out, const uint8_t *b, int n)   /* two letters a word, the first one in the high byte */
{
  int i;
  for (i = 0; i < n; ++i) { uint8_t c = b[i ^ 1]; out[i] = (char)(c >= 32 && c < 127 ? c : ' '); }
  while (n > 0 && out[n - 1] == ' ') --n;
  out[n] = 0;
}
static uint16_t id_w(const uint8_t *b, int i) { return (uint16_t)(b[2 * i] | (unsigned)b[2 * i + 1] << 8); }

int isa8888_ide_identify(isa8888_ide *s, int unit, isa8888_ide_drive *d)
{
  uint8_t b[512];
  int i, rc;
  memset(d, 0, sizeof(*d));
  s->why = NULL;
  id_select(s, unit, 0);
  s->status = id_rd(s, ID_R_STATUS);
  if (s->failed) return -1;
  if (s->status == 0 || s->status == 0xFF || s->status == 0x7F) {
    /* an ATAPI drive has status 0 after a reset, with its sign in two registers */
    if (s->status != 0 || id_rd(s, ID_R_MID) != 0x14 || id_rd(s, ID_R_HIGH) != 0xEB) return s->failed ? -1 : ISA8888_IDE_NONE;
  }
  if (!id_ready(s, ID_LONG_US)) return id_fail(s, "the drive stays busy");
  rc = id_command(s, 0xEC);
  if (rc < 0) return -1;
  if (rc) {
    if (id_rd(s, ID_R_MID) == 0x14 && id_rd(s, ID_R_HIGH) == 0xEB) { d->packet = 1; rc = id_command(s, 0xA1); }
    if (rc > 0 && s->status == 0) rc = ISA8888_IDE_NONE;   /* the other drive answers for one that is not there */
    if (s->failed) return -1;
    if (rc) return rc;
  }
  if (id_words(s, b, 256) != 0) return -1;
  (void)id_rd(s, ID_R_STATUS);
  for (i = 1; i < 256 && b[2 * i + 1] == b[1]; ++i) { }
  if (i == 256) { s->why = "the high bytes of the data are all the same"; return s->failed ? -1 : ISA8888_IDE_8BIT; }
  id_text(d->firmware, b + 46, 8);
  id_text(d->model, b + 54, 40);
  if (d->packet) { d->kind = id_w(b, 0) >> 8 & 0x1F; return s->failed ? -1 : 0; }
  d->cyls = id_w(b, 1); d->heads = id_w(b, 3); d->secs = id_w(b, 6);
  if ((id_w(b, 53) & 1u) && id_w(b, 54) && id_w(b, 55) && id_w(b, 56)) {      /* as it is set now */
    d->cyls = id_w(b, 54); d->heads = id_w(b, 55); d->secs = id_w(b, 56);
  }
  d->lba = (id_w(b, 49) & 0x200u) != 0;
  d->sectors = d->lba ? (uint32_t)id_w(b, 61) << 16 | id_w(b, 60) : (uint32_t)d->cyls * d->heads * d->secs;
  return s->failed ? -1 : 0;
}

/* The registers of a read or a write; the command is still to come. */
static int id_place(isa8888_ide *s, int unit, const isa8888_ide_drive *d, uint32_t lba, unsigned n)
{
  s->why = NULL;
  s->status = s->error = 0;
  if (d->packet || !n || n > 128 || lba >= d->sectors || n > d->sectors - lba) { s->why = "no such sectors"; return ISA8888_IDE_ERROR; }
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  if (d->lba) id_select(s, unit, (uint8_t)(0x40u | (lba >> 24 & 15u)));
  else {
    uint32_t cyl = lba / ((uint32_t)d->heads * d->secs), left = lba % ((uint32_t)d->heads * d->secs);
    id_select(s, unit, (uint8_t)(left / d->secs & 15u));
    lba = cyl << 8 | (left % d->secs + 1u);
  }
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  id_wr(s, ID_R_COUNT, (uint8_t)n);
  id_wr(s, ID_R_LOW, (uint8_t)(lba & 0xFFu));
  id_wr(s, ID_R_MID, (uint8_t)(lba >> 8 & 0xFFu));
  id_wr(s, ID_R_HIGH, (uint8_t)(lba >> 16 & 0xFFu));
  return 0;
}
/* The drive's turn between two sectors.  0 = it is ready for the next one */
static int id_next(isa8888_ide *s)
{
  (void)id_get(s, s->ctl);
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  if (s->status & (ID_ST_ERR | ID_ST_DF)) return id_fail(s, "the drive reports an error");
  if (!(s->status & ID_ST_DRQ)) return id_fail(s, "the drive stopped early");
  return 0;
}
static int id_end(isa8888_ide *s, const char *more)
{
  (void)id_get(s, s->ctl);
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  if (s->status & (ID_ST_ERR | ID_ST_DF)) return id_fail(s, "the drive reports an error");
  if (s->status & ID_ST_DRQ) return id_fail(s, more);
  return 0;
}

int isa8888_ide_read(isa8888_ide *s, int unit, const isa8888_ide_drive *d, uint32_t lba, unsigned n, uint8_t *buf)
{
  unsigned i;
  int rc = id_place(s, unit, d, lba, n);
  if (rc) return rc;
  for (i = 0; i < n; ++i) {
    if ((rc = i ? id_next(s) : id_command(s, 0x20)) != 0) return rc;
    if (id_words(s, buf + 512ul * i, 256) != 0) return -1;
  }
  return id_end(s, "the drive has more data than it should");
}

int isa8888_ide_write(isa8888_ide *s, int unit, const isa8888_ide_drive *d, uint32_t lba, unsigned n, const uint8_t *buf)
{
  unsigned i, k;
  const uint8_t *p;
  int rc = id_place(s, unit, d, lba, n);
  if (rc) return rc;
  for (i = 0; i < n; ++i) {
    if ((rc = i ? id_next(s) : id_command(s, 0x30)) != 0) return rc;
    p = buf + 512ul * i;
    for (k = 0; k < 512u; k += 2)
      if (s->failed || s->be->port_write16(s->be->ctx, s->cmd, (uint16_t)(p[k] | (unsigned)p[k + 1] << 8)) != 0) { s->failed = 1; return -1; }
  }
  if ((rc = id_end(s, "the drive wants more data than it should")) != 0) return rc;
  id_wr(s, ID_R_STATUS, 0xE7);             /* flush cache: a drive that does not know it has none */
  if (!id_ready(s, ID_LONG_US)) return id_fail(s, "the drive stays busy");
  if (s->status & ID_ST_DF) return id_fail(s, "the drive reports an error");
  if ((s->status & ID_ST_ERR) && !((s->error = id_rd(s, ID_R_ERROR)) & 0x04)) return id_fail(s, "the drive reports an error");
  return s->failed ? -1 : 0;
}

int isa8888_ide_packet(isa8888_ide *s, int unit, const uint8_t *cdb, uint8_t *buf, uint32_t len, uint32_t *got)
{
  int i, rc;
  *got = 0;
  s->why = NULL;
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  id_select(s, unit, 0);
  if (!id_ready(s, ID_CMD_US)) return id_fail(s, "the drive stays busy");
  id_wr(s, ID_R_ERROR, 0);                 /* no DMA */
  id_wr(s, ID_R_MID, 0x00);                /* 2 KB at a time at most */
  id_wr(s, ID_R_HIGH, 0x08);
  if ((rc = id_command(s, 0xA0)) != 0) return rc;
  for (i = 0; i < 12; i += 2)
    if (s->failed || s->be->port_write16(s->be->ctx, s->cmd, (uint16_t)(cdb[i] | (unsigned)cdb[i + 1] << 8)) != 0) { s->failed = 1; return -1; }
  (void)id_get(s, s->ctl);
  for (;;) {
    uint32_t n, take;
    uint8_t why;
    if (!id_ready(s, ID_LONG_US)) return id_fail(s, "the drive stays busy");
    if (s->status & (ID_ST_ERR | ID_ST_DF)) return id_fail(s, "the drive refuses");      /* error 7:4 = the sense key */
    if (!(s->status & ID_ST_DRQ)) return 0;
    why = id_rd(s, ID_R_COUNT);
    n = id_rd(s, ID_R_MID);
    n |= (uint32_t)id_rd(s, ID_R_HIGH) << 8;
    if (s->failed) return -1;
    if ((why & 3) != 2 || !n) { rc = id_fail(s, "the drive wants data"); return id_reset(s) != 0 ? -1 : rc; }
    take = n < len - *got ? n : len - *got;
    if (id_words(s, take ? buf + *got : NULL, take / 2u) != 0) return -1;
    *got += take / 2u * 2u;
    if (id_words(s, NULL, (n + 1u) / 2u - take / 2u) != 0) return -1;   /* no room for the rest */
    (void)id_get(s, s->ctl);
  }
}
