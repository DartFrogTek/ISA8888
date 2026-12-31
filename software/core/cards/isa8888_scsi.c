/* SPDX-License-Identifier: MIT */
/* A SCSI card with an NCR 5380: see isa8888_scsi.h. */
#include "isa8888_scsi.h"
#include <string.h>

/* 5380 registers */
#define NC_R_DATA 0      /* read: the bus, write: what to drive */
#define NC_R_ICR  1
#define NC_R_MODE 2
#define NC_R_TCR  3
#define NC_R_STAT 4      /* read; write = select enable */
#define NC_R_BSR  5      /* read; write = start DMA send */
#define NC_R_CLR  7      /* a read clears the interrupt */

#define NC_ICR_RST 0x80
#define NC_ICR_AIP 0x40  /* read: arbitration in progress */
#define NC_ICR_LOST 0x20 /* read */
#define NC_ICR_ACK 0x10
#define NC_ICR_BSY 0x08
#define NC_ICR_SEL 0x04
#define NC_ICR_ATN 0x02
#define NC_ICR_DATA 0x01
#define NC_MODE_ARB 0x01
#define NC_MODE_DMA  0x02
#define NC_MODE_BUSY 0x04 /* tell when BSY goes away */
#define NC_MODE_EOP  0x08 /* tell when the count is over */
#define NC_MODE_TARGET 0x40
#define NC_TCR_SENT  0x80 /* read, 53C80: the last byte is out */
#define NC_BSR_END   0x80 /* the count is over */
#define NC_ST_RST 0x80
#define NC_ST_BSY 0x40
#define NC_ST_REQ 0x20
#define NC_ST_PHASE 0x1C /* MSG, C/D, I/O */
#define NC_ST_IO  0x04
#define NC_ST_SEL 0x02
#define NC_ST_DBP 0x01
#define NC_PH_COMMAND 0x08
#define NC_PH_DATA_IN 0x04
#define NC_PH_STATUS  0x0C
#define NC_PH_MSG_OUT 0x18
#define NC_PH_MSG_IN  0x1C

/* the 53C400's control and status register */
#define NC_CS_RESET  0x80 /* write */
#define NC_CS_5380   0x80 /* read: the 5380's registers can be used */
#define NC_CS_IN     0x40 /* from the drive */
#define NC_CS_BASE   0x10
#define NC_CS_WAIT   0x04 /* read: the buffer is not ready for the PC */
#define NC_CS_IRQ    0x01 /* read: the 5380 has something to say */
#define NC_BLOCK 128u

#define NC_HOST_ID 0x80
#define NC_REQ_US  10000000ul   /* how long a drive may think */
#define NC_ACK_US  1000000ul
#define NC_BUF_US  2000000ul    /* for 128 bytes, once the drive has begun */

/* ISA8888_SCSI_SMALL: a resident driver does without the tests of the bus lines */
#ifndef ISA8888_SCSI_SMALL
const char *isa8888_scsi_line_name(int line)
{
  static const char *const n[ISA8888_SCSI_LINES] = {
    "DB0", "DB1", "DB2", "DB3", "DB4", "DB5", "DB6", "DB7", "DBP", "SEL", "BSY", "ATN", "ACK", "REQ", "MSG", "C/D", "I/O", "RST"
  };
  return line >= 0 && line < ISA8888_SCSI_LINES ? n[line] : "?";
}
int isa8888_scsi_line_pin(int line)
{
  static const uint8_t p[ISA8888_SCSI_LINES] = { 2, 4, 6, 8, 10, 12, 14, 16, 18, 44, 36, 32, 38, 48, 42, 46, 50, 40 };
  return line >= 0 && line < ISA8888_SCSI_LINES ? p[line] : 0;
}
#endif

static uint8_t nc_rd(isa8888_scsi *s, int reg)
{
  uint8_t v = 0xFF;
  if (!s->failed && s->be->port_read(s->be->ctx, (uint16_t)(s->base + reg), &v) != 0) s->failed = 1;
  return s->failed ? 0xFF : v;
}
static void nc_put(isa8888_scsi *s, uint16_t port, uint8_t v)
{
  if (!s->failed && s->be->port_write(s->be->ctx, port, v) != 0) s->failed = 1;
}
/* a write, and a read of the mode register, which changes nothing */
static void nc_wr(isa8888_scsi *s, int reg, uint8_t v)
{
  nc_put(s, (uint16_t)(s->base + reg), v);
  (void)nc_rd(s, NC_R_MODE);
}
static void nc_wait_us(isa8888_scsi *s, uint32_t us)
{
  uint64_t t;
  if (s->failed) return;
  if (us >= 20000ul && s->be->sleep_ms) { s->be->sleep_ms(s->be->ctx, us / 1000u); return; }
  if (s->be->spin_us) { s->be->spin_us(s->be->ctx, us); return; }
  if (!s->be->now_us) return;
  t = s->be->now_us(s->be->ctx) + us;
  while (s->be->now_us(s->be->ctx) < t) { }
}
/* 1 = (register & mask) == want within `us` */
static int nc_wait_for(isa8888_scsi *s, int reg, uint8_t mask, uint8_t want, uint32_t us)
{
  uint64_t t = s->be->now_us ? s->be->now_us(s->be->ctx) + us : 0;
  uint32_t n = 0;
  for (;;) {
    int late = s->be->now_us ? s->be->now_us(s->be->ctx) >= t : ++n > us;
    uint8_t v = nc_rd(s, reg);
    if (s->failed) return 0;
    if ((v & mask) == want) return 1;
    if (late) return 0;           /* looked once more after the time was up */
  }
}
static void nc_release(isa8888_scsi *s)
{
  nc_wr(s, NC_R_ICR, 0);
  nc_wr(s, NC_R_MODE, 0);
  nc_wr(s, NC_R_TCR, 0);
  nc_wr(s, NC_R_STAT, 0);               /* no answer to a selection or reselection */
  (void)nc_rd(s, NC_R_CLR);
}

/* the key, then `cfg`: 80h | base number, or 0 = off.  `look` is read behind it. */
static int nc_config(const isa8888_backend *be, uint16_t wake, uint16_t p379, uint8_t cfg, uint16_t look)
{
  /* the numbers of Linux's g_NCR5380.c for the 53C400A and the DTC436 */
  static const uint8_t key[4] = { 0xB9, 0xC5, 0xAE, 0xA6 };
  int k;
  uint8_t v;
  if (be->port_write(be->ctx, wake, 0x59) != 0) return -1;
  for (k = 0; k < 4; ++k)                       /* no read in between: the key may start over */
    if (be->port_write(be->ctx, p379, key[k]) != 0) return -1;
  if (be->port_write(be->ctx, p379, cfg) != 0) return -1;
  return be->port_read(be->ctx, look, &v) != 0 ? -1 : 0;
}

int isa8888_scsi_off(const isa8888_backend *be, uint16_t wake, uint16_t p379, uint16_t look)
{
  return nc_config(be, wake, p379, 0, look);
}

int isa8888_scsi_wake(const isa8888_backend *be, uint16_t wake, uint16_t p379, uint16_t isa_port, uint16_t port)
{
  static const uint16_t base[8] = { 0x220, 0x240, 0x280, 0x2A0, 0x2C0, 0x300, 0x320, 0x340 };
  int i;
  for (i = 0; i < 8 && base[i] != isa_port; ++i) { }
  if (i == 8 || i == 3 || i == 4) return 1;
  if (nc_config(be, wake, p379, 0, port) != 0) return -1;
  return nc_config(be, wake, p379, (uint8_t)(0x80 | i), port);
}

int isa8888_scsi_open(isa8888_scsi *s, const isa8888_backend *be, uint16_t port)
{
  static const uint8_t t[2] = { 0x05, 0x0A };
  int layout, i, ok;
  uint8_t v = 0xFF;
  memset(s, 0, sizeof(*s));
  s->be = be;
  for (i = 0; i < 16; ++i) {
    if (be->port_read(be->ctx, (uint16_t)(port + i), &v) != 0) { s->failed = 1; return -1; }
    if (v != 0xFF) break;
  }
  if (i == 16) return 1;
  for (layout = 0; layout < 2; ++layout) {
    s->plain400 = layout;
    s->base = (uint16_t)(port + (layout ? 8 : 0));
    s->csr = (uint16_t)(port + (layout ? 0 : 9));
    s->count = (uint16_t)(port + (layout ? 1 : 10));
    s->window = (uint16_t)(port + (layout ? 4 : 8));
    nc_put(s, s->csr, 0x80);         /* the 53C400's reset, then the 5380 on the bus */
    (void)nc_rd(s, NC_R_MODE);
    nc_put(s, s->csr, 0x10);
    nc_release(s);
    ok = nc_rd(s, NC_R_MODE) == 0;
    for (i = 0; i < 2 && ok; ++i) {
      nc_wr(s, NC_R_TCR, t[i]);
      ok = (nc_rd(s, NC_R_TCR) & 0x0F) == t[i];
      nc_wr(s, NC_R_MODE, (uint8_t)(t[i] << 2 & 0x30));   /* parity check, or its interrupt */
      ok = ok && nc_rd(s, NC_R_MODE) == (t[i] << 2 & 0x30);
    }
    nc_release(s);
    if (s->failed) return -1;
    if (ok) return 0;
  }
  return 1;
}

static int nc_odd(uint8_t v)
{
  v ^= (uint8_t)(v >> 4); v ^= (uint8_t)(v >> 2); v ^= (uint8_t)(v >> 1);
  return v & 1;
}
#ifndef ISA8888_SCSI_SMALL
static uint32_t nc_lines(isa8888_scsi *s)
{
  static const uint8_t st[8][2] = {
    { NC_ST_SEL, ISA8888_SCSI_L_SEL }, { NC_ST_BSY, ISA8888_SCSI_L_BSY }, { NC_ST_REQ, ISA8888_SCSI_L_REQ }, { 0x10, ISA8888_SCSI_L_MSG },
    { 0x08, ISA8888_SCSI_L_CD }, { NC_ST_IO, ISA8888_SCSI_L_IO }, { NC_ST_RST, ISA8888_SCSI_L_RST }, { NC_ST_DBP, ISA8888_SCSI_L_PARITY }
  };
  uint32_t r = nc_rd(s, NC_R_DATA);
  uint8_t v = nc_rd(s, NC_R_STAT);
  int i;
  for (i = 0; i < 8; ++i)
    if (v & st[i][0]) r |= 1ul << st[i][1];
  v = nc_rd(s, NC_R_BSR);
  if (v & 0x02) r |= 1ul << ISA8888_SCSI_L_ATN;
  if (v & 0x01) r |= 1ul << ISA8888_SCSI_L_ACK;
  return r;
}

int isa8888_scsi_lines(isa8888_scsi *s, isa8888_scsi_lines_report *r)
{
  int i, bad;
  memset(r, 0, sizeof(*r));
  nc_release(s);
  r->idle = nc_lines(s);
  bad = r->idle != 0;
  for (i = 0; i < ISA8888_SCSI_L_RST; ++i) {
    uint32_t want = 1ul << i, v;
    uint8_t icr = 0, tcr = 0;
    if (i < 8) { nc_wr(s, NC_R_DATA, (uint8_t)(1u << i)); icr = NC_ICR_DATA; }   /* one bit: the parity stays off */
    else switch (i) {
      case ISA8888_SCSI_L_PARITY: nc_wr(s, NC_R_DATA, 0); icr = NC_ICR_DATA; break;
      case ISA8888_SCSI_L_SEL: icr = NC_ICR_SEL; break;
      case ISA8888_SCSI_L_BSY: icr = NC_ICR_BSY; break;
      case ISA8888_SCSI_L_ATN: icr = NC_ICR_ATN; break;
      case ISA8888_SCSI_L_ACK: icr = NC_ICR_ACK; break;
      case ISA8888_SCSI_L_REQ: tcr = 8; break;
      case ISA8888_SCSI_L_MSG: tcr = 4; break;
      case ISA8888_SCSI_L_CD:  tcr = 2; break;
      default: tcr = 1; break;
    }
    if (tcr) { nc_wr(s, NC_R_MODE, NC_MODE_TARGET); nc_wr(s, NC_R_TCR, tcr); }   /* these four are a drive's */
    else nc_wr(s, NC_R_ICR, icr);
    nc_wait_us(s, 5);
    v = nc_lines(s) & ~r->idle;
    if (tcr) { nc_wr(s, NC_R_TCR, 0); nc_wr(s, NC_R_MODE, 0); }
    else nc_wr(s, NC_R_ICR, 0);
    if (s->failed) return -1;
    if (!(v & want) && !(r->idle & want)) { r->dead |= want; bad = 1; }
    r->with[i] = v & ~want;
    if (r->with[i]) bad = 1;
    nc_wait_us(s, 5);
  }
  nc_release(s);
  return s->failed ? -1 : bad;
}

long isa8888_scsi_quiet(isa8888_scsi *s, uint32_t ms, uint32_t on[ISA8888_SCSI_LINES])
{
  uint64_t end;
  long looks = 0;
  int i;
  for (i = 0; i < ISA8888_SCSI_LINES; ++i) on[i] = 0;
  nc_release(s);
  end = s->be->now_us ? s->be->now_us(s->be->ctx) + ms * 1000ul : 0;
  do {
    uint32_t v = nc_lines(s);
    if (s->failed) return -1;
    ++looks;
    for (i = 0; v && i < ISA8888_SCSI_LINES; ++i)
      if (v & 1ul << i) ++on[i];
  } while (s->be->now_us ? s->be->now_us(s->be->ctx) < end : looks < 10000);
  return looks;
}
long isa8888_scsi_patterns(isa8888_scsi *s, unsigned n, uint32_t *lines)
{
  unsigned x = 0xACE1u, i;
  long bad = 0;
  *lines = 0;
  nc_release(s);
  nc_wr(s, NC_R_ICR, NC_ICR_DATA);
  for (i = 0; i < n && !s->failed; ++i) {
    uint8_t w = (uint8_t)(i & 1 ? ~x : x);      /* every other one turns most lines around */
    uint32_t want = w | (nc_odd(w) ? 0 : 1ul << ISA8888_SCSI_L_PARITY), a, b;
    nc_wr(s, NC_R_DATA, w);
    a = nc_lines(s) ^ want;
    b = nc_lines(s) ^ want;
    if (a | b) { ++bad; *lines |= a | b; }
    if (i & 1) x = x >> 1 ^ (x & 1 ? 0xB400u : 0);
  }
  nc_release(s);
  return s->failed ? -1 : bad;
}
#endif

int isa8888_scsi_reset(isa8888_scsi *s)
{
  nc_release(s);
  nc_wr(s, NC_R_ICR, NC_ICR_RST);
  nc_wait_us(s, 100);
  nc_wr(s, NC_R_ICR, 0);
  (void)nc_rd(s, NC_R_CLR);
  nc_wait_us(s, 500000ul);
  return s->failed ? -1 : 0;
}

/* BSY within `us`, and still there at the next four looks: a spike is no answer */
static int nc_wait_bsy(isa8888_scsi *s, uint32_t us)
{
  uint64_t t0 = s->be->now_us ? s->be->now_us(s->be->ctx) : 0, now;
  uint32_t left = us;
  int i;
  for (;;) {
    if (!nc_wait_for(s, NC_R_STAT, NC_ST_BSY, NC_ST_BSY, left)) return 0;
    for (i = 0; i < 4 && (nc_rd(s, NC_R_STAT) & NC_ST_BSY); ++i) { }
    if (s->failed) return 0;
    now = s->be->now_us ? s->be->now_us(s->be->ctx) : t0;
    s->bsy_after_us = (uint32_t)(now - t0);
    if (i == 4) return 1;
    ++s->blips;
    if (now - t0 >= us || !s->be->now_us) return 0;
    left = us - (uint32_t)(now - t0);
  }
}

/* 0 = the drive has the bus (ATN is on), 1 = nobody there, 2 = failed */
static int nc_select_drive(isa8888_scsi *s, int id)
{
  const uint8_t atn = s->no_identify ? 0 : NC_ICR_ATN;
  nc_release(s);
  if (!nc_wait_for(s, NC_R_STAT, NC_ST_BSY | NC_ST_SEL, 0, 1000000ul)) { s->bus_busy = 1; s->why = "the bus stays busy"; return 2; }
  nc_wr(s, NC_R_DATA, NC_HOST_ID);
  nc_wr(s, NC_R_MODE, NC_MODE_ARB);
  if (!nc_wait_for(s, NC_R_ICR, NC_ICR_AIP, NC_ICR_AIP, 100000ul)) { nc_wr(s, NC_R_MODE, 0); s->why = "the chip gets no bus (arbitration)"; return 2; }
  nc_wait_us(s, 3);
  if (nc_rd(s, NC_R_ICR) & NC_ICR_LOST) { nc_wr(s, NC_R_MODE, 0); s->why = "another device took the bus"; return 2; }
  nc_wr(s, NC_R_ICR, NC_ICR_SEL);
  nc_wait_us(s, 2);
  nc_wr(s, NC_R_DATA, (uint8_t)(NC_HOST_ID | 1u << id));
  nc_wr(s, NC_R_ICR, (uint8_t)(NC_ICR_BSY | NC_ICR_DATA | NC_ICR_SEL | atn));
  nc_wr(s, NC_R_MODE, 0);
  nc_wr(s, NC_R_ICR, (uint8_t)(NC_ICR_DATA | NC_ICR_SEL | atn));
  nc_wait_us(s, 1);
  if (!nc_wait_bsy(s, 250000ul)) {
    nc_wr(s, NC_R_ICR, (uint8_t)(NC_ICR_SEL | atn));      /* the IDs go first, then one more look */
    if (!nc_wait_bsy(s, 500)) { nc_release(s); return 1; }
  }
  nc_wr(s, NC_R_ICR, (uint8_t)(NC_ICR_DATA | atn));
  nc_wr(s, NC_R_ICR, atn);
  return 0;
}

/* what the chip says at each step of the fast mode; the last places keep the end */
static void nc_note(isa8888_scsi *s, uint8_t v)
{
  uint32_t t = s->be->now_us ? (uint32_t)(s->be->now_us(s->be->ctx) - s->t0) : 0;
  if (s->n_seen && s->seen[s->n_seen - 1].v == v) { ++s->seen[s->n_seen - 1].times; return; }
  if (s->n_seen == ISA8888_SCSI_SEEN) --s->n_seen;
  s->seen[s->n_seen].v = v;
  s->seen[s->n_seen].at_us = t;
  s->seen[s->n_seen++].times = 1;
}
/* The 53C400's status once (v & mask) == want, or with `irq` once the 5380 calls; -1 = neither
   in time.  Linux's g_NCR5380.c: the DTC436 hangs when it is asked without a pause.  A chip that
   hangs is off the bus: every bit reads as 1. */
static int nc_cs_wait(isa8888_scsi *s, uint8_t mask, uint8_t want, int irq, uint32_t us)
{
  uint64_t t = s->be->now_us ? s->be->now_us(s->be->ctx) + us : 0;
  uint32_t n = 0;
  for (;;) {
    int late = s->be->now_us ? s->be->now_us(s->be->ctx) >= t : ++n > us / 4u;
    uint8_t v = 0xFF;
    nc_wait_us(s, 4);
    if (!s->failed && s->be->port_read(s->be->ctx, s->csr, &v) != 0) s->failed = 1;
    if (s->failed) return -1;
    nc_note(s, v);
    if (v == 0xFF) return -1;
    if ((v & mask) == want || (irq && (v & NC_CS_IRQ))) return v;
    if (late) return -1;
  }
}
/* `len` bytes (128 to 32640, whole 128s) through the 53C400's buffer: the chip does the bus's
   handshake.  The drive asks for a byte of the data phase `ph` when this starts.  Until the
   status says so, the 5380's registers are not to be touched, not even to read back a write.
   The buffer of a DTC436 is 16 bits wide: a byte access there loses the other byte.
   0 = done, 2 = not (s->why). */
static int nc_buffered(isa8888_scsi *s, int ph, uint8_t *in, const uint8_t *out, uint32_t len)
{
  const int wide = !(s->how & ISA8888_SCSI_BYTES) && s->be->port_read16 && s->be->port_write16;
  uint32_t k = 0, i;
  int v, ok = 0;
  uint8_t left = 0xFF;
  uint16_t w;
  s->n_seen = 0;
  s->t0 = s->be->now_us ? s->be->now_us(s->be->ctx) : 0;
  if (s->how & ISA8888_SCSI_RESET_FIRST) {
    nc_put(s, s->csr, NC_CS_RESET);
    nc_wait_us(s, 10);
    nc_put(s, s->csr, NC_CS_BASE);
    nc_wait_us(s, 10);
  }
  (void)nc_rd(s, NC_R_CLR);                /* no old call from before */
  s->before[0] = nc_rd(s, NC_R_STAT);
  s->before[1] = nc_rd(s, NC_R_BSR);
  nc_put(s, (uint16_t)(s->base + NC_R_TCR), (uint8_t)(ph >> 2));
  nc_put(s, (uint16_t)(s->base + NC_R_MODE), NC_MODE_DMA | NC_MODE_BUSY | NC_MODE_EOP);
  nc_put(s, (uint16_t)(s->base + NC_R_ICR), in ? 0 : NC_ICR_DATA);
  nc_wait_us(s, 1);
  nc_put(s, (uint16_t)(s->base + (in ? NC_R_CLR : NC_R_BSR)), 0);       /* written: start receiving, or sending */
  nc_wait_us(s, 1);
  nc_put(s, s->csr, (uint8_t)(NC_CS_BASE | (in ? NC_CS_IN : 0)));
  nc_put(s, s->count, (uint8_t)(len / NC_BLOCK));
  while (!s->failed) {
    /* from the drive: a DTC436 calls early, a block or more before the end, so that says nothing */
    v = nc_cs_wait(s, NC_CS_WAIT, 0, !in, NC_BUF_US);
    if (v < 0 || (v & NC_CS_WAIT)) break;
    if (!in) {
      if (k >= len) {
        if (s->be->port_read(s->be->ctx, s->count, &left) != 0) { s->failed = 1; break; }
        if (!left) { ok = 1; break; }
      }
      if (v & NC_CS_IRQ) break;
      if (k >= len) continue;
      for (i = 0; i < NC_BLOCK && !s->failed; ++i, ++k)
        if (!wide) nc_put(s, s->window, out[k]);
        else {
          if (s->be->port_write16(s->be->ctx, s->window, (uint16_t)(out[k] | (uint16_t)out[k + 1] << 8)) != 0) s->failed = 1;
          ++i; ++k;
        }
    } else {
      for (i = 0; i < NC_BLOCK && !s->failed; ++i, ++k)
        if (!wide) { if (s->be->port_read(s->be->ctx, s->window, &in[k]) != 0) s->failed = 1; }
        else {
          if (s->be->port_read16(s->be->ctx, s->window, &w) != 0) { s->failed = 1; break; }
          in[k] = (uint8_t)w; in[k + 1] = (uint8_t)(w >> 8);
          ++i; ++k;
        }
      if (k >= len) { ok = 1; break; }
    }
  }
  s->through = k;
  if (s->failed) return 2;
  if (ok && nc_cs_wait(s, NC_CS_5380, NC_CS_5380, 0, 100000ul) >= 0) {
    /* the 5380's own signs of the end.  All bytes went through, so a chip that lacks one is noted
       and not waited for again; the caller compares the data */
    if (!in && !nc_wait_for(s, NC_R_TCR, NC_TCR_SENT, NC_TCR_SENT, s->no_end & 1 ? 1000ul : NC_ACK_US)) s->no_end |= 1;
    if (!nc_wait_for(s, NC_R_BSR, NC_BSR_END, NC_BSR_END, s->no_end & 2 ? 1000ul : NC_ACK_US)) s->no_end |= 2;
  } else ok = 0;
  if (!ok) {
    for (i = 0; i < 4; ++i)                /* the counter, two that no paper names, and the index in the buffer */
      if (s->be->port_read(s->be->ctx, (uint16_t)(s->count + i), &s->after[i]) != 0) s->failed = 1;
    nc_put(s, s->csr, NC_CS_RESET);
    nc_wait_us(s, 10);
    nc_put(s, s->csr, NC_CS_BASE);
    nc_wait_us(s, 10);
  }
  nc_wr(s, NC_R_MODE, 0);
  nc_wr(s, NC_R_ICR, 0);
  (void)nc_rd(s, NC_R_CLR);
  if (!ok) s->buffer_fault = 1;
  if (!ok) s->why = "the chip's buffer did not get through";
  return ok ? 0 : 2;
}

/* `buf` takes data, `out` gives it: one of them is NULL */
/* One read of the status can fall into a change of the bus: some lines are then old and some new.
   With a BlueSCSI about one command in a hundred showed REQ in a phase that never was (2026-12-27).
   Between two bytes of data the phase cannot change, so only the other reads are done twice. */
static int nc_cmd(isa8888_scsi *s, int id, const uint8_t *cdb, int n, uint8_t *buf, const uint8_t *out, uint32_t len, uint32_t *got, uint8_t *status)
{
  int rc, at = 0, have = 0, last = -1, done = 0;
  unsigned flaps = 0;
  uint32_t k = 0;
  uint64_t since;
  s->why = NULL;
  s->buffer_fault = s->bus_busy = 0;
  s->bsy_after_us = s->bsy_for_us = 0;
  s->n_message_out = s->n_command = s->n_status = s->n_message_in = 0;
  s->n_data = 0;
  *got = 0;
  *status = 0xFF;
  rc = nc_select_drive(s, id);
  if (s->failed) return -1;
  if (rc == 1) return 1;
  since = s->be->now_us ? s->be->now_us(s->be->ctx) : 0;
  while (!rc) {
    uint64_t end = s->be->now_us ? s->be->now_us(s->be->ctx) + NC_REQ_US : 0;
    uint32_t tries = 0;
    uint8_t st, b = 0;
    int ph;
    for (;;) {
      st = nc_rd(s, NC_R_STAT);
      if (s->failed) return -1;
      if (st & NC_ST_RST) {                    /* 2026-12-29: seen once after "command complete", with all the data right */
        uint8_t again = nc_rd(s, NC_R_STAT);
        if (s->failed) return -1;
        if (!(again & NC_ST_RST) && ++flaps < 1000) {
          if (!s->unsure++) { s->looks[0] = st; s->looks[1] = again; }
          continue;
        }
        s->why = "somebody reset the bus"; break;
      }
      if (!(st & NC_ST_BSY)) { if (!(nc_rd(s, NC_R_STAT) & NC_ST_BSY)) break; continue; }
      if (st & NC_ST_REQ) break;
      if (s->be->now_us ? (++tries & 15) == 0 && s->be->now_us(s->be->ctx) >= end : ++tries > NC_REQ_US) { s->why = "the drive stopped asking (no REQ)"; break; }
    }
    if (s->why) { rc = 2; break; }
    if (!(st & NC_ST_BSY)) {
      if (last < 0 && s->be->now_us) s->bsy_for_us = (uint32_t)(s->be->now_us(s->be->ctx) - since);
      if (!have) { s->why = "the drive left the bus early"; rc = 2; }
      break;
    }
    ph = st & NC_ST_PHASE;
    if (ph != last || k >= len || (ph != NC_PH_DATA_IN && ph)) {
      uint8_t again = nc_rd(s, NC_R_STAT);
      if (s->failed) return -1;
      if ((st ^ again) & (NC_ST_RST | NC_ST_BSY | NC_ST_REQ | NC_ST_PHASE)) {
        if (!s->unsure++) { s->looks[0] = st; s->looks[1] = again; }
        if (++flaps < 1000) continue;
        s->why = "the bus does not come to rest"; rc = 2; break;
      }
    }
    if (ph != last) { nc_wr(s, NC_R_TCR, (uint8_t)(ph >> 2)); last = ph; }
    if (len >= 512 && k < len && ((ph == NC_PH_DATA_IN && buf && (s->fast & ISA8888_SCSI_FAST_READ)) ||
                                  (!ph && out && (s->fast & ISA8888_SCSI_FAST_WRITE)))) {
      uint32_t m = len - k;
      /* a DTC436 corrupts longer writes now and then, says Linux */
      if (m > (buf ? 16384u : 512u)) m = buf ? 16384u : 512u;
      m -= m % NC_BLOCK;
      if (m) {
        rc = nc_buffered(s, ph, buf ? buf + k : NULL, out ? out + k : NULL, m);
        if (s->failed) return -1;
        if (!rc) s->n_data = k += m;
        continue;
      }
    }
    if (s->n_message_out > 8 || s->n_status > 8 || s->n_message_in > 64) { s->why = "the drive asks for the same thing over and over (wrong parity?)"; rc = 2; break; }
    if (ph & NC_ST_IO) {
      b = nc_rd(s, NC_R_DATA);
      if ((st & NC_ST_DBP) != (nc_odd(b) ? 0 : NC_ST_DBP)) ++s->parity_bad;
      if (ph == NC_PH_DATA_IN) { if (buf && k < len) buf[k] = b; s->n_data = ++k; }
      else if (ph == NC_PH_STATUS) { *status = b; have = 1; ++s->n_status; }
      else if (ph == NC_PH_MSG_IN) { ++s->n_message_in; if (have && !b) done = 1; }
      else { s->why = "a bus phase that does not exist"; rc = 2; break; }
      nc_put(s, (uint16_t)(s->base + NC_R_ICR), NC_ICR_ACK);
    } else {
      if (ph == NC_PH_COMMAND) {
        if (at >= n) { s->why = "the drive wants a longer command"; rc = 2; break; }
        b = cdb[at++];
        ++s->n_command;
      } else if (ph == NC_PH_MSG_OUT) { b = 0x80; ++s->n_message_out; }   /* identify: LUN 0, stay connected */
      else if (!ph && out && k < len) { b = out[k]; s->n_data = ++k; }
      else { s->why = ph ? "a bus phase that does not exist" : out ? "the drive wants more data than the command said" : "the drive wants data for a read command"; rc = 2; break; }
      nc_wr(s, NC_R_DATA, b);
      nc_wr(s, NC_R_ICR, NC_ICR_DATA);                       /* ATN goes off here */
      nc_wr(s, NC_R_ICR, NC_ICR_DATA | NC_ICR_ACK);
    }
    if (!nc_wait_for(s, NC_R_STAT, NC_ST_REQ, 0, NC_ACK_US)) {
      if (s->failed) return -1;
      s->why = "the drive did not take ACK (REQ stays on)"; rc = 2; break;
    }
    nc_put(s, (uint16_t)(s->base + NC_R_ICR), 0);
  }
  if (rc == 2) { s->at_fault[0] = nc_rd(s, NC_R_STAT); s->at_fault[1] = (uint8_t)(have | done << 1); }
  *got = k < len ? k : len;
  nc_release(s);
  if (rc == 2 && isa8888_scsi_reset(s) != 0) return -1;
  return s->failed ? -1 : rc;
}
int isa8888_scsi_cmd(isa8888_scsi *s, int id, const uint8_t *cdb, int n, uint8_t *buf, uint32_t len, uint32_t *got, uint8_t *status)
{
  return nc_cmd(s, id, cdb, n, buf, NULL, len, got, status);
}
int isa8888_scsi_write(isa8888_scsi *s, int id, const uint8_t *cdb, int n, const uint8_t *data, uint32_t len, uint32_t *put, uint8_t *status)
{
  return nc_cmd(s, id, cdb, n, NULL, data, len, put, status);
}
