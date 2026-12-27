/* SPDX-License-Identifier: MIT */
/* A Panasonic CD-ROM drive by port I/O: see isa8888_mke.h. */
#include "isa8888_mke.h"
#include <string.h>

#define MK_RD(p, v) do { if (be->port_read(be->ctx, (uint16_t)(p), (v)) != 0) return -1; } while (0)
#define MK_WR(p, v) do { if (be->port_write(be->ctx, (uint16_t)(p), (uint8_t)(v)) != 0) return -1; } while (0)
/* a write, then a read of a port that does not mind */
#define MK_WQ(p, v, q) do { uint8_t q_; MK_WR(p, v); MK_RD(q, &q_); } while (0)

/* until (port & mask) == want: 0, 1 = not in time, -1 */
static int mke_wait(const isa8888_backend *be, uint16_t port, uint8_t mask, uint8_t want, uint32_t us)
{
  uint64_t end = be->now_us(be->ctx) + us;
  uint8_t v;
  do {
    MK_RD(port, &v);
    if ((v & mask) == want) return 0;
  } while (be->now_us(be->ctx) < end);
  return 1;
}

/* ---- Panasonic CD-ROM ----
   +0 command, answer and data; +1 status when read (bit 1 low = data waits, bit 2 low = an
   answer waits, bit 3 low = an error), answer (0) or data (1) at +0 when written; +3 drive number */
static int mke_answer(const isa8888_backend *be, uint16_t port, uint8_t *p, unsigned n, uint32_t us)
{
  int rc;
  for (; n; --n) {
    if ((rc = mke_wait(be, (uint16_t)(port + 1u), 0x04, 0, us)) != 0) return rc;
    MK_RD(port, p++);
  }
  return 0;
}
static int mke_cmd(const isa8888_backend *be, uint16_t port, const uint8_t c[7])
{
  int i;
  MK_WQ(port + 1u, 0, port + 1u);
  for (i = 0; i < 7; ++i) MK_WQ(port, c[i], port + 1u);
  return 0;
}
/* empties what the drive still holds: at most two sectors */
static int mke_drain(const isa8888_backend *be, uint16_t port)
{
  uint8_t s, v;
  unsigned i;
  MK_WQ(port + 1u, 1, port + 1u);
  for (i = 0; i < 4096u; ++i) { MK_RD(port + 1u, &s); if (s & 2) break; MK_RD(port, &v); }
  MK_WQ(port + 1u, 0, port + 1u);
  for (i = 0; i < 64u; ++i) { MK_RD(port + 1u, &s); if (s & 4) break; MK_RD(port, &v); }
  return 0;
}
int isa8888_mke_open(const isa8888_backend *be, uint16_t port, char version[13])
{
  static const uint8_t ver[7] = { 0x83 }, err[7] = { 0x82 };
  uint8_t b[13], s;
  int rc, i;
  memset(version, 0, 13);
  MK_WQ(port + 3u, 0, port + 1u);                    /* drive 0 */
  MK_RD(port + 1u, &s);
  if (s == 0) return 1;
  if (mke_drain(be, port) != 0) return -1;
  /* abort, so that a new command can start.  A PicoGUS answers the first one only right
     after it started; after any command it needs a byte more, and after a command that was
     cut off up to seven more (seen on the M93p, 2026-12-27). */
  for (i = 0, rc = 1; i < 14 && rc == 1; ++i) {
    MK_WQ(port, 0x08, port + 1u);
    rc = mke_answer(be, port, b, 1, 2000ul);
  }
  if (rc == 1) rc = mke_answer(be, port, b, 1, 100000ul);
  if (rc != 0) return rc;
  if (mke_drain(be, port) != 0) return -1;
  if (mke_cmd(be, port, ver) != 0) return -1;
  if ((rc = mke_answer(be, port, b, 13, 100000ul)) != 0) return rc;
  if (b[0] != 'C' || b[1] != 'R') return 1;
  for (i = 0; i < 12 && b[i] >= 32 && b[i] < 127; ++i) version[i] = (char)b[i];
  if (mke_cmd(be, port, err) != 0) return -1;     /* reading the old errors clears them */
  return mke_answer(be, port, b, 9, 100000ul);
}
int isa8888_mke_status(const isa8888_backend *be, uint16_t port, uint8_t *st)
{
  static const uint8_t c[7] = { 0x05 };
  if (mke_cmd(be, port, c) != 0) return -1;
  return mke_answer(be, port, st, 1, 100000ul);
}
int isa8888_mke_info(const isa8888_backend *be, uint16_t port, uint8_t *first, uint8_t *last, uint32_t *sectors)
{
  static const uint8_t c[7] = { 0x8B };
  uint8_t b[7];
  int rc;
  uint32_t t;
  if (mke_drain(be, port) != 0 || mke_cmd(be, port, c) != 0) return -1;
  if ((rc = mke_answer(be, port, b, 7, 100000ul)) != 0) return rc;
  *first = b[1]; *last = b[2];
  t = ((uint32_t)b[3] * 60u + b[4]) * 75u + b[5];
  *sectors = t > 150u ? t - 150u : 0;
  return 0;
}
int isa8888_mke_read(const isa8888_backend *be, uint16_t port, uint32_t lba, unsigned n, uint8_t *buf)
{
  uint8_t c[7] = { 0x10, 0, 0, 0, 0, 0, 0 }, st;
  const uint32_t t = lba + 150u;
  unsigned i;
  int rc = 0;
  c[1] = (uint8_t)(t / 4500u); c[2] = (uint8_t)(t / 75u % 60u); c[3] = (uint8_t)(t % 75u); c[6] = (uint8_t)n;
  if (mke_drain(be, port) != 0 || mke_cmd(be, port, c) != 0) return -1;
  for (; n && !rc; --n) {
    if ((rc = mke_wait(be, (uint16_t)(port + 1u), 0x02, 0, 3000000ul)) < 0) return -1;
    if (rc) break;
    MK_WQ(port + 1u, 1, port + 1u);
    for (i = 0; i < 2048u; ++i) MK_RD(port, buf++);
    MK_WQ(port + 1u, 0, port + 1u);
  }
  if (rc) return 1;
  if ((rc = mke_answer(be, port, &st, 1, 1000000ul)) != 0) return rc;
  return st & ISA8888_MKE_ERROR ? 1 : 0;
}

static uint32_t mke_frames(const uint8_t *msf) { return ((uint32_t)msf[0] * 60u + msf[1]) * 75u + msf[2]; }
static void mke_msf(uint8_t *msf, uint32_t frames)
{
  msf[0] = (uint8_t)(frames / 4500u); msf[1] = (uint8_t)(frames / 75u % 60u); msf[2] = (uint8_t)(frames % 75u);
}
/* a command, then its answer of n bytes, the status last */
static int mke_ask(const isa8888_backend *be, uint16_t port, const uint8_t c[7], uint8_t *b, unsigned n)
{
  if (mke_drain(be, port) != 0 || mke_cmd(be, port, c) != 0) return -1;
  return mke_answer(be, port, b, n, 100000ul);
}
int isa8888_mke_errors(const isa8888_backend *be, uint16_t port, uint8_t *code)
{
  static const uint8_t c[7] = { 0x82 };
  uint8_t b[9];
  int rc = mke_ask(be, port, c, b, 9);
  *code = rc ? 0 : b[0];
  return rc;
}
int isa8888_mke_track(const isa8888_backend *be, uint16_t port, uint8_t track, uint32_t *lba, uint8_t *data)
{
  uint8_t c[7] = { 0x8C, 0, 0, 0, 0, 0, 0 }, b[9];
  uint32_t t;
  int rc;
  c[2] = track;
  if ((rc = mke_ask(be, port, c, b, 9)) != 0) return rc;
  if (b[2] != track) return 1;
  t = mke_frames(b + 4);
  *lba = t > 150u ? t - 150u : 0;
  *data = (uint8_t)(b[1] >> 2 & 1u);
  return 0;
}
int isa8888_mke_play(const isa8888_backend *be, uint16_t port, uint32_t lba, uint32_t end)
{
  uint8_t c[7] = { 0x0E, 0, 0, 0, 0, 0, 0 }, st;
  int rc;
  mke_msf(c + 1, lba + 150u);
  mke_msf(c + 4, end + 150u);
  if ((rc = mke_ask(be, port, c, &st, 1)) != 0) return rc;
  return st & ISA8888_MKE_PLAYING ? 0 : 1;
}
int isa8888_mke_pause(const isa8888_backend *be, uint16_t port, int resume)
{
  uint8_t c[7] = { 0x0D, 0, 0, 0, 0, 0, 0 }, st;
  c[1] = resume ? 0x80 : 0;
  return mke_ask(be, port, c, &st, 1);
}
int isa8888_mke_stop(const isa8888_backend *be, uint16_t port)
{
  static const uint8_t c[7] = { 0x01, 0, 2, 0, 0, 0, 0 };   /* a seek ends the music */
  uint8_t st;
  return mke_ask(be, port, c, &st, 1);
}
int isa8888_mke_where(const isa8888_backend *be, uint16_t port, uint8_t *track, uint32_t *lba, uint32_t *rel)
{
  static const uint8_t c[7] = { 0x87 };
  uint8_t b[12];
  uint32_t t;
  int rc = mke_ask(be, port, c, b, 12);
  if (rc) return rc;
  *track = b[2];
  t = mke_frames(b + 4);
  *lba = t > 150u ? t - 150u : 0;
  *rel = mke_frames(b + 7);
  return 0;
}
