/* SPDX-License-Identifier: MIT */
/* The other faces of a PicoGUS: see isa8888_pgus.h. */
#include "isa8888_pgus.h"
#include "isa8888_gf1.h"
#include <string.h>

#define PG_RD(p, v) do { if (be->port_read(be->ctx, (uint16_t)(p), (v)) != 0) return -1; } while (0)
#define PG_WR(p, v) do { if (be->port_write(be->ctx, (uint16_t)(p), (uint8_t)(v)) != 0) return -1; } while (0)
/* a write, then a read of a port that does not mind */
#define PG_WQ(p, v, q) do { uint8_t q_; PG_WR(p, v); PG_RD(q, &q_); } while (0)

static uint64_t pg_now(const isa8888_backend *be) { return be->now_us(be->ctx); }
/* until (port & mask) == want: 0, 1 = not in time, -1 */
static int pg_wait(const isa8888_backend *be, uint16_t port, uint8_t mask, uint8_t want, uint32_t us)
{
  uint64_t end = pg_now(be) + us;
  uint8_t v;
  do {
    PG_RD(port, &v);
    if ((v & mask) == want) return 0;
  } while (pg_now(be) < end);
  return 1;
}
static void pg_pause(const isa8888_backend *be, uint32_t us)
{
  uint64_t end = pg_now(be) + us;
  while (pg_now(be) < end) { }
}

unsigned isa8888_pgus_has(unsigned mode)
{
  static const uint8_t extra[8] = { 0, 0, ISA8888_PGUS_OPL | ISA8888_PGUS_MOUSE, 0,
    ISA8888_PGUS_TANDY | ISA8888_PGUS_CMS | ISA8888_PGUS_MOUSE, ISA8888_PGUS_OPL | ISA8888_PGUS_CD, ISA8888_PGUS_MOUSE | ISA8888_PGUS_CD, 0 };
  return mode >= 1 && mode <= 6 ? extra[mode] | ISA8888_PGUS_MPU | ISA8888_PGUS_JOY : 0;
}

int isa8888_pgus_get8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t *v)
{
  return isa8888_pgus_read8(be, ctrl, cmd, v) != 0 ? -1 : 0;
}
int isa8888_pgus_get(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint16_t *v)
{
  uint8_t lo, hi;
  if (isa8888_pgus_select(be, ctrl, cmd) != 0) return -1;
  PG_RD(ctrl + 1u, &lo);
  PG_RD(ctrl + 2u, &hi);
  *v = (uint16_t)(lo | (unsigned)hi << 8);
  return 0;
}
int isa8888_pgus_set8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t v)
{
  if (isa8888_pgus_select(be, ctrl, cmd) != 0) return -1;
  PG_WQ(ctrl + 2u, v, ctrl);
  return 0;
}
int isa8888_pgus_set(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint16_t v)
{
  if (isa8888_pgus_select(be, ctrl, cmd) != 0) return -1;
  PG_WR(ctrl + 1u, v & 0xFFu);
  PG_WQ(ctrl + 2u, v >> 8, ctrl);
  return 0;
}

/* ---- MPU-401: status bit 6 = not ready for a byte, bit 7 = no byte waits ---- */
static int mpu_drain(const isa8888_backend *be, uint16_t port)
{
  uint8_t s, v;
  int i;
  for (i = 0; i < 64; ++i) {
    PG_RD(port + 1u, &s);
    if (s & 0x80) return 0;
    PG_RD(port, &v);
  }
  return 1;
}
static int mpu_get(const isa8888_backend *be, uint16_t port, uint8_t *v)
{
  int rc = pg_wait(be, (uint16_t)(port + 1u), 0x80, 0, 50000ul);
  if (rc) return rc;
  PG_RD(port, v);
  return 0;
}
/* a command and its acknowledge; other bytes before that are thrown away */
static int mpu_cmd(const isa8888_backend *be, uint16_t port, uint8_t cmd)
{
  uint8_t v = 0;
  int rc, i;
  if ((rc = pg_wait(be, (uint16_t)(port + 1u), 0x40, 0, 100000ul)) != 0) return rc;
  PG_WQ(port + 1u, cmd, port + 1u);
  for (i = 0; i < 16; ++i) {
    if ((rc = mpu_get(be, port, &v)) != 0) return rc;
    if (v == 0xFE) return 0;
  }
  return 1;
}
static int mpu_ask(const isa8888_backend *be, uint16_t port, uint8_t cmd, uint8_t *v)
{
  int rc = mpu_cmd(be, port, cmd);
  return rc ? rc : mpu_get(be, port, v);
}
int isa8888_mpu_open(const isa8888_backend *be, uint16_t port, isa8888_mpu *m)
{
  uint8_t s;
  int rc;
  memset(m, 0, sizeof(*m));
  PG_RD(port + 1u, &s);
  if (s == 0xFF && ((rc = pg_wait(be, (uint16_t)(port + 1u), 0x40, 0, 20000ul)) != 0)) return rc;   /* no card */
  if ((rc = mpu_drain(be, port)) != 0) return rc;
  rc = mpu_cmd(be, port, 0xFF);
  if (rc > 0) rc = mpu_cmd(be, port, 0xFF);       /* one in UART mode does not acknowledge the first */
  if (rc) return rc;
  if ((rc = mpu_ask(be, port, 0xAC, &m->version)) < 0) return -1;
  if (!rc && (rc = mpu_ask(be, port, 0xAD, &m->revision)) < 0) return -1;
  if (!rc && (rc = mpu_ask(be, port, 0xAF, &m->tempo)) < 0) return -1;
  m->smart = rc == 0;
  if (!m->smart && mpu_drain(be, port) < 0) return -1;
  return mpu_cmd(be, port, 0x3F);
}
int isa8888_mpu_send(const isa8888_backend *be, uint16_t port, const uint8_t *p, unsigned n)
{
  int rc;
  for (; n; --n) {
    if ((rc = pg_wait(be, (uint16_t)(port + 1u), 0x40, 0, 100000ul)) != 0) return rc;
    PG_WQ(port, *p++, port + 1u);
  }
  return 0;
}
int isa8888_mpu_close(const isa8888_backend *be, uint16_t port)
{
  uint8_t b[3], ch;
  int rc = 0;
  for (ch = 0; ch < 16 && !rc; ++ch) {
    b[0] = (uint8_t)(0xB0 | ch); b[1] = 123; b[2] = 0;
    rc = isa8888_mpu_send(be, port, b, 3);
  }
  if (rc < 0) return -1;
  pg_pause(be, 20000ul);                          /* 48 bytes at 31250 bit/s: 15 ms */
  PG_WQ(port + 1u, 0xFF, port + 1u);
  return rc;
}

/* ---- Tandy: SN76496, 3.579545 MHz / 32 / n ---- */
int isa8888_tandy_tone(const isa8888_backend *be, uint16_t port, uint16_t quiet, int voice, unsigned hz)
{
  unsigned n = hz ? (unsigned)(111861ul / hz) : 0, v = (unsigned)(voice & 3) << 5;
  if (n > 1023) n = 1023;
  if (hz) {
    PG_WQ(port, 0x80u | v | (n & 15u), quiet);
    PG_WQ(port, n >> 4, quiet);
  }
  PG_WQ(port, 0x90u | v | (hz ? 2u : 15u), quiet);
  return 0;
}

/* ---- CMS: two SAA1099, six voices each; 226h is kept and comes back at 22Ah ---- */
int isa8888_cms_find(const isa8888_backend *be, uint16_t port)
{
  static const uint8_t t[2] = { 0xC6, 0x39 };
  uint8_t v;
  int i;
  for (i = 0; i < 2; ++i) {
    PG_WR(port + 6u, t[i]);
    PG_RD(port + 10u, &v);
    if (v != t[i]) return 1;
  }
  return 0;
}
static int cms_reg(const isa8888_backend *be, uint16_t port, int chip, unsigned reg, unsigned v)
{
  PG_WQ(port + 1u + 2u * (unsigned)chip, reg, port + 10u);
  PG_WQ(port + 2u * (unsigned)chip, v, port + 10u);
  return 0;
}
int isa8888_cms_tone(const isa8888_backend *be, uint16_t port, int voice, unsigned hz)
{
  const int chip = voice / 6, k = voice % 6;
  unsigned oct = 0, d;
  if (!hz) return cms_reg(be, port, chip, 0x14, 0) || cms_reg(be, port, chip, 0x1C, 0) ? -1 : 0;
  /* hz = 13982 * 2^octave / (511 - n), with a 7.159 MHz clock */
  while (oct < 7 && (13982ul << oct) / hz < 256ul) ++oct;
  d = (unsigned)((13982ul << oct) / hz);
  if (d > 511) d = 511;
  if (d < 256) d = 256;
  if (cms_reg(be, port, chip, 0x1C, 1) || cms_reg(be, port, chip, 0x15, 0) || cms_reg(be, port, chip, 0x18, 0) || cms_reg(be, port, chip, 0x19, 0) ||
      cms_reg(be, port, chip, (unsigned)k, voice & 1 ? 0xC0u : 0x0Cu) || cms_reg(be, port, chip, 8u + (unsigned)k, 511u - d) ||
      cms_reg(be, port, chip, 0x10u + (unsigned)k / 2u, k & 1 ? oct << 4 : oct) || cms_reg(be, port, chip, 0x14, 1u << k)) return -1;
  return 0;
}

/* ---- OPL ---- */
static int opl_reg(const isa8888_backend *be, uint16_t port, unsigned reg, unsigned v)
{
  uint8_t s;
  int i;
  PG_WR(port, reg);
  for (i = 0; i < 6; ++i) PG_RD(port, &s);
  PG_WR(port + 1u, v);
  for (i = 0; i < 35; ++i) PG_RD(port, &s);
  return 0;
}
int isa8888_opl_find(const isa8888_backend *be, uint16_t port)
{
  uint8_t a, b;
  if (opl_reg(be, port, 4, 0x60) || opl_reg(be, port, 4, 0x80)) return -1;
  PG_RD(port, &a);
  if (opl_reg(be, port, 2, 0xFF) || opl_reg(be, port, 4, 0x21)) return -1;
  pg_pause(be, 200);
  PG_RD(port, &b);
  if (opl_reg(be, port, 4, 0x60) || opl_reg(be, port, 4, 0x80)) return -1;
  return (a & 0xE0) == 0 && (b & 0xE0) == 0xC0 ? 0 : 1;
}
int isa8888_opl_tone(const isa8888_backend *be, uint16_t port, unsigned hz)
{
  static const uint8_t ins[11][2] = { {0x20, 0x01}, {0x40, 0x10}, {0x60, 0xF0}, {0x80, 0x77}, {0x23, 0x01}, {0x43, 0x00},
                                      {0x63, 0xF0}, {0x83, 0x77}, {0xC0, 0x30}, {0xE0, 0x00}, {0xE3, 0x00} };
  unsigned block = 0, i;
  uint32_t f;
  if (!hz) return opl_reg(be, port, 0xB0, 0);
  for (i = 0; i < 11; ++i) if (opl_reg(be, port, ins[i][0], ins[i][1])) return -1;
  /* f = hz * 2^(20 - block) / 49716 */
  while (block < 7 && ((uint32_t)hz << (20u - block)) / 49716ul > 1023ul) ++block;
  f = ((uint32_t)hz << (20u - block)) / 49716ul;
  return opl_reg(be, port, 0xA0, (unsigned)(f & 0xFFu)) || opl_reg(be, port, 0xB0, 0x20u | block << 2 | (unsigned)(f >> 8)) ? -1 : 0;
}

/* ---- serial mouse: Microsoft packets, 3 bytes of 7 bits, the first has bit 6 ---- */
int isa8888_mouse_open(const isa8888_backend *be, uint16_t port, isa8888_mouse *m)
{
  uint8_t s, v;
  unsigned n = 0;
  uint64_t end;
  memset(m, 0, sizeof(*m));
  PG_WR(port + 7u, 0x5A); PG_RD(port + 7u, &v);
  PG_WR(port + 7u, 0xA5); PG_RD(port + 7u, &s);
  if (v != 0x5A || s != 0xA5) return 1;
  PG_WQ(port + 1u, 0, port + 7u);
  PG_WQ(port + 3u, 0x80, port + 7u); PG_WQ(port, 96, port + 7u); PG_WQ(port + 1u, 0, port + 7u);   /* 1200 bit/s */
  PG_WQ(port + 3u, 0x02, port + 7u);                 /* 7 bits, 1 stop bit */
  PG_WQ(port + 4u, 0x01, port + 7u);                 /* RTS off: the mouse resets */
  pg_pause(be, 150000ul);
  for (n = 0; n < 32; ++n) { PG_RD(port + 5u, &s); if (!(s & 1)) break; PG_RD(port, &v); }
  PG_WQ(port + 4u, 0x03, port + 7u);                 /* RTS on: it says what it is */
  n = 0;
  end = pg_now(be) + 500000ul;
  while (pg_now(be) < end) {
    PG_RD(port + 5u, &s);
    if (!(s & 1)) continue;
    PG_RD(port, &v);
    v &= 0x7F;
    if (!n) {
      if (v == 'M') { m->id[n++] = 'M'; end = pg_now(be) + 30000ul; }   /* 'M', then perhaps '3' or 'Z' */
    } else {
      if (v == '3' || v == 'Z') m->id[1] = (char)v;
      else if (v & 0x40) { m->pkt[0] = v; m->have = 1; }                /* it moves already */
      break;
    }
  }
  return m->id[0] == 'M' ? 0 : 1;
}
int isa8888_mouse_poll(const isa8888_backend *be, uint16_t port, isa8888_mouse *m)
{
  uint8_t s, v;
  int x, y;
  PG_RD(port + 5u, &s);
  if (!(s & 1)) return 1;
  PG_RD(port, &v);
  if (v & 0x40) m->have = 0;
  else if (!m->have || m->have > 2) return 1;
  m->pkt[m->have++] = v;
  if (m->have < 3) return 1;
  x = (int)((m->pkt[0] & 3u) << 6 | (m->pkt[1] & 0x3Fu));
  y = (int)((m->pkt[0] & 12u) << 4 | (m->pkt[2] & 0x3Fu));
  if (x > 127) x -= 256;
  if (y > 127) y -= 256;
  m->x += x; m->y += y;
  m->buttons |= (unsigned)(m->pkt[0] >> 4) & 3u;   /* 2 = left, 1 = right */
  ++m->packets;
  return 0;
}
int isa8888_mouse_close(const isa8888_backend *be, uint16_t port)
{
  PG_WQ(port + 4u, 0, port + 7u);
  return 0;
}
