/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * pg8888, the program of the second CPU core: looks at the PC's own video card,
 * packs what changed and sends it to the PicoGFX on the ISA8888.  DOS and the
 * game know nothing of it and lose no time, but for the moments when the VGA's
 * registers are read: those have an index port that both cores would use at the
 * same time.  So this core asks the first one to hold still (win_open), which
 * happens in the clock chip's interrupt, for less than half a millisecond.
 *
 * No interrupts here, no DOS, no BIOS.  Packing and the card's protocol are those
 * of the DOSBox-X glue (isa8888_picogfx.cpp) with its headers, glue/picogfx.
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
#include "pg_mail.h"
#include "../../../emulators/dosbox-x/glue/picogfx/pgfx_code.h"

extern pg_mail *mailbox;
#pragma aux mailbox "*_"
extern u32 has_sse2;
#pragma aux has_sse2 "*_"
extern void vread16(void *to, const void *from, u32 n);
#pragma aux vread16 "*_" parm [eax] [edx] [ebx] modify exact [eax edx];

extern u8 inb(u32 p);
#pragma aux inb = "in al,dx" parm [edx] value [al] modify exact [al];
extern u16 inw(u32 p);
#pragma aux inw = "in ax,dx" parm [edx] value [ax] modify exact [ax];
extern void outb(u32 p, u8 v);
#pragma aux outb = "out dx,al" parm [edx] [al] modify exact [];
extern void outw(u32 p, u16 v);
#pragma aux outw = "out dx,ax" parm [edx] [ax] modify exact [];
extern void outd(u32 p, u32 v);
#pragma aux outd = "out dx,eax" parm [edx] [eax] modify exact [];
extern u32 tsc(void);
#pragma aux tsc = ".586" "rdtsc" value [eax] modify exact [eax edx];
/* TSC counts to microseconds */
extern u32 mulhi(u32 a, u32 b);
#pragma aux mulhi = "mul edx" parm [eax] [edx] value [edx] modify exact [eax edx];
extern void pause(void);
#pragma aux pause = "db 0F3h,90h" modify exact [];

enum { R_ID = 0, R_STATUS = 1, R_DATA = 2, R_CONTROL = 3, R_VERSION = 5, R_SPEED = 6, R_BULK = 8 };
enum { SPEED_FIRST = 8, SPEED_LAST = 4, RESENT_MAX = 10 };
enum { S_BUSY = 1, S_REPLY = 2, S_ERROR = 4, S_ROOM = 8 };
enum { C_RESET = 1, C_SUBMIT = 2, C_ACK = 3, C_WATCH = 4, C_NO_WATCH = 5 };
#define SLOW_US   20000u                /* an access this long: hands off the card until power off */
#define HOLD_US   400u                  /* what the first core holds still at a time */
#define ALONE_US  100000u               /* it does not come: go on without it, */
#define ALONE2_US 2000u                 /* ... and do not wait that long until the clock runs again */
#define SPARE     0xFFFFu               /* the last byte of each plane: for the latches */
#define WIDE      1024u

static volatile pg_mail *m;
static u32 here;                        /* this image's place in memory */
static u32 mult, base;
static int stopped;
static u8 seq;
static unsigned speed, noisy, in_row;
static int wire;
static gfx_coder code;
static u8 out[PGFX_PACK_MAX];
static u8 px[PGFX_W * PGFX_H + 64];
static u16 pal[256];
static u8 light[256];
static u8 rgb[768];                     /* as the DAC has it */
static u8 plane[4][38400 + 32];         /* 640x480 */
static u8 line[2][WIDE + 64];
static u8 attr[21];
static u32 last_card;                   /* TSC of its last access */
static u32 ms_read, ms_pack, ms_bus;    /* the rests below 1 ms, in microseconds */

static u32 us(u32 counts) { return mulhi(counts, mult); }
static u32 since(u32 t0) { return us(tsc() - t0); }
static void wait_us(u32 n) { const u32 t = tsc(); while (since(t) < n) pause(); }
#define MEM(a) ((u8 *)((u32)(a) - here))

void core_crash(u32 what, u32 where);
#pragma aux core_crash "*_" parm [eax] [edx];
void core_crash(u32 what, u32 where) {
  m->fault = what + 1u;
  m->fault_at = where;
  m->want = 0;
  m->state = PG_CRASHED;
}

/* ---- the card.  Each access is timed. ---- */

static void timed(u32 t0, u32 port) {
  const u32 n = since(t0);
  last_card = tsc();
  if (n > m->max_us) m->max_us = n;
  if (n >= SLOW_US && !stopped) {
    stopped = 1;
    m->slow_us = n;
    m->slow_port = port;
    m->state = PG_SLOW;
  }
}
static int rd(unsigned reg) {
  u32 t;
  u8 v;
  if (stopped) return -1;
  t = tsc();
  v = inb(base + reg);
  timed(t, base + reg);
  return v;
}
static int wr(unsigned reg, u8 v) {
  u32 t;
  if (stopped) return 0;
  t = tsc();
  outb(base + reg, v);
  timed(t, base + reg);
  return !stopped;
}
static int wr32(u32 v) {
  u32 t;
  if (stopped) return 0;
  t = tsc();
  outd(base + R_BULK, v);
  timed(t, base + R_BULK);
  return !stopped;
}
static int wait_card(unsigned bits) {
  const u32 t0 = tsc();
  for (;;) {
    const int st = rd(R_STATUS);
    if (st < 0 || st == 0xFF) return -1;
    if (st & (int)bits) return st;
    if (since(t0) > 1000000u) return -1;
  }
}
static int submit(u8 op, const u8 *data, u8 n) {
  gfx_packet p;
  unsigned i;
  gfx_packet_make(&p, GFX_REQ, op, ++seq, data, n);
  if (!wr(R_CONTROL, C_RESET)) return 0;
  for (i = 0; i < GFX_BYTES; i++)
    if (!wr(R_DATA, p.b[i])) return 0;
  return wr(R_CONTROL, C_SUBMIT);
}
static int set_speed(unsigned v) {
  speed = v;
  noisy = 0;
  m->speed = v;
  return wr(R_SPEED, (u8)v) && rd(R_SPEED) == (int)v;
}
static int reset_card(void) {
  const u32 t0 = tsc();
  do {
    int st;
    if (!wr(R_CONTROL, C_RESET)) return 0;
    st = rd(R_STATUS);
    if (st < 0 || st == 0xFF) return 0;
    if (!(st & S_BUSY)) return 1;
  } while (since(t0) < 1000000u);
  return 0;
}
static u8 check(void) {
  gfx_packet r;
  unsigned i;
  if (rd(R_ID) != 0xD2) return PG_NO_CARD;
  if (rd(R_VERSION) < 5) return PG_OLD_HOST;
  if (!reset_card() || !submit(GFX_INFO, NULL, 0) || wait_card(S_REPLY) < 0) return PG_NO_ANSWER;
  for (i = 0; i < GFX_BYTES; i++) r.b[i] = (u8)rd(R_DATA);
  wr(R_CONTROL, C_ACK);
  if (!gfx_packet_valid(&r, GFX_RSP) || r.b[1] != GFX_OK) return PG_NO_PICO;
  if (r.b[4] < 6) return PG_OLD_PICO;
  if (!set_speed(SPEED_FIRST)) return PG_NO_SPEED;
  wr(R_CONTROL, C_WATCH);
  return PG_OK;
}
static int send(u32 n) {
  u8 d[9], head[8];
  u16 crc = 0xFFFF;
  u32 at = 0, i;
  int st;
  memset(d, 0, sizeof d);
  gfx_put32(d, n);
  d[8] = GFX_PACKED;
  wire = 0;
  if (!submit(GFX_BLOCK, d, 9)) return 0;
  while (at < n) {
    const u32 k = n - at < GFX_CHUNK_BYTES ? n - at : GFX_CHUNK_BYTES;
    for (i = 0; i < k; i++) crc = gfx_crc_add(crc, out[at + i]);
    st = wait_card(S_ROOM | S_REPLY);
    if (st < 0 || (st & S_REPLY)) goto bad;
    for (i = 0; i + 4 <= k; i += 4)
      if (!wr32(*(u32 *)(out + at + i))) return 0;
    for (; i < k; i++)
      if (!wr(R_BULK, out[at + i])) return 0;
    at += k;
  }
  st = wait_card(S_REPLY);
  if (st < 0 || (st & S_ERROR)) goto bad;
  for (i = 0; i < sizeof head; i++) head[i] = (u8)rd(R_DATA);
  noisy += gfx_u16(head + 6);
  m->resent += gfx_u16(head + 6);
  if (gfx_u16(head + 4) != crc) return 0;
  return wr(R_CONTROL, C_ACK);
bad:
  if (st >= 0 && (st & S_REPLY)) {
    int c;
    rd(R_DATA);
    c = rd(R_DATA);
    wire = c == GFX_LINK_ERROR || c == GFX_BAD_PACKET;
  }
  return 0;
}
/* Without an access for 3 s the card says on its monitor that the PC has stopped. */
static void alive(void) {
  if (since(last_card) > 400000u) rd(R_STATUS);
}

/* ---- the first core holds still ---- */

static u32 win_t;
static int win_is, win_held, no_clock;
static u32 crtc;                        /* 3D4h, or 3B4h */
static u8 ix_sr, ix_gr, ix_cr, gr4, gr5;
static int dac_i, dac_same;             /* the DAC's place; it was there one window before, too */

static int dac_place(void) { return inb(0x3C8) | (inb(0x3C7) & 3) << 8; }

/* 0: a mode is being set, or the user wants no picture */
static int win_open(void) {
  u32 t = tsc();
  int i;
  while (m->busy) {
    alive();
    if (m->off || since(t) > 2000000u) return 0;
    pause();
  }
  m->want = 1;
  t = tsc();
  while (!m->parked && since(t) < (no_clock ? ALONE2_US : ALONE_US)) pause();
  win_held = m->parked;
  no_clock = !win_held;
  if (!win_held) { m->want = 0; m->alone++; }
  else m->holds++;
  if (m->busy) { m->want = 0; return 0; }
  win_t = tsc();
  win_is = 1;
  ix_sr = inb(0x3C4);
  ix_gr = inb(0x3CE);
  crtc = inb(0x3CC) & 1 ? 0x3D4 : 0x3B4;
  ix_cr = inb(crtc);
  outb(0x3CE, 4); gr4 = inb(0x3CF);
  outb(0x3CE, 5); gr5 = inb(0x3CF);
  i = dac_place();
  dac_same = i == dac_i;
  dac_i = i;
  return 1;
}

/* Reading a plane fills the card's four latches, and a game that was between its
   own read and write would write our bytes.  So they go to a spare byte first
   and come back from there.  What was in it is put back too; if a game writes
   something there later, that one byte may be an old one. */
static u8 spare[4], keep_sr2, keep_gr[9];
static int spare_known, latched;
#define LATCH(at) (*(volatile u8 *)MEM(0xA0000u + (at)))
static void latches_save(void) {
  static const u8 set[9] = { 0, 0, 0, 0, 0, 1, 0, 0, 0xFF };
  unsigned i;
  if (latched) return;
  for (i = 0; i < 9; i++) {
    if (i != 1 && i != 3 && i != 8) continue;
    outb(0x3CE, (u8)i);
    keep_gr[i] = inb(0x3CF);
    outb(0x3CF, set[i]);
  }
  outb(0x3C4, 2);
  keep_sr2 = inb(0x3C5);
  outb(0x3CE, 5);
  if (!spare_known) {                   /* the first time costs what the latches had */
    outb(0x3CF, (u8)(gr5 & 0xF4));
    for (i = 0; i < 4; i++) { outw(0x3CE, (u16)(4 | i << 8)); spare[i] = LATCH(SPARE); }
    outb(0x3CE, 5);
    spare_known = 1;
  }
  outb(0x3C5, 15);
  outb(0x3CF, (u8)((gr5 & 0xF4) | 1));
  LATCH(SPARE) = 0;                     /* write mode 1: the latches */
  outb(0x3CF, (u8)(gr5 & 0xF4));        /* for our reads */
  latched = 1;
}
static void latches_back(void) {
  unsigned i;
  if (!latched) return;
  latched = 0;
  outb(0x3CE, 5);
  outb(0x3CF, (u8)(gr5 & 0xF4));
  i = LATCH(SPARE);
  outb(0x3C4, 2);
  for (i = 0; i < 4; i++) { outb(0x3C5, (u8)(1u << i)); LATCH(SPARE) = spare[i]; }
  outb(0x3C5, keep_sr2);
  for (i = 0; i < 9; i++)
    if (i == 1 || i == 3 || i == 8) outw(0x3CE, (u16)(i | keep_gr[i] << 8));
}
static void win_close(void) {
  const u32 t = tsc();
  if (!win_is) return;
  latches_back();
  outw(0x3CE, (u16)(4 | gr4 << 8));
  outw(0x3CE, (u16)(5 | gr5 << 8));
  outb(crtc, ix_cr);
  outb(0x3C4, ix_sr);
  outb(0x3CE, ix_gr);
  win_is = 0;
  if (win_held && !m->parked) m->alone++; /* it went on too early */
  m->want = 0;
  while (m->parked && since(t) < ALONE_US) pause();
}
/* Long enough?  Then let it go on for a while.  0: give up, as win_open. */
static int win_more(void) {
  if (since(win_t) < HOLD_US) return 1;
  win_close();
  return win_open();
}
static u8 cr(u8 i) { outb(crtc, i); return inb(crtc + 1); }
static u8 sr(u8 i) { outb(0x3C4, i); return inb(0x3C5); }
static u8 gr(u8 i) { outb(0x3CE, i); return inb(0x3CF); }

/* The DAC's colors.  Not while the game writes them: its place in the DAC would
   be lost.  A place that has not moved since the last window is no such write. */
static int read_dac(void) {
  unsigned i;
  for (i = 0; i < 256;) {
    if (!dac_same) return 1;            /* another time */
    outb(0x3C7, (u8)i);
    do {
      rgb[i * 3] = inb(0x3C9);
      rgb[i * 3 + 1] = inb(0x3C9);
      rgb[i * 3 + 2] = inb(0x3C9);
      i++;
    } while (i < 256 && ((i & 7) || since(win_t) < HOLD_US));
    if (dac_i >> 8 == 3) outb(0x3C7, (u8)(dac_i - 1));
    else outb(0x3C8, (u8)dac_i);
    if (i < 256 && !win_more()) return 0;
  }
  return 1;
}
/* Which DAC color each of the 16 is, and how text looks.  Its one port takes an
   index and a value in turns; CRT register 24h says whose turn it is. */
static void read_attr(void) {
  unsigned i;
  u8 ix;
  if (cr(0x24) & 0x80) return;
  ix = inb(0x3C0);
  for (i = 0; i < 21; i++) {
    inb(crtc + 6);
    outb(0x3C0, (u8)i);
    attr[i] = inb(0x3C1);
  }
  inb(crtc + 6);
  outb(0x3C0, (u8)(ix | 0x20));
  inb(crtc + 6);
}

/* ---- what the video card shows ---- */

typedef struct view {
  u32 kind, w, h;                       /* pixels, or characters and rows */
  u32 mem, start, pitch;                /* bytes of one plane; characters */
  u32 split;                            /* from this row on the picture is from the memory's start */
  u32 cursor, shape;
} view;
static view v;

static void vread(u8 *to, u32 from, u32 n) {
  if (m->wide) {
    u8 b[16];
    const u32 off = from & 15;
    if (off) {
      const u32 k = 16 - off < n ? 16 - off : n;
      vread16(b, MEM(from - off), 16);
      memcpy(to, b + off, k);
      to += k; from += k; n -= k;
    }
    vread16(to, MEM(from), n & ~15u);
    to += n & ~15u; from += n & ~15u; n &= 15;
    if (n) { vread16(b, MEM(from), 16); memcpy(to, b, n); }
    return;
  }
  while (n && (from & 3)) { *to++ = *(volatile u8 *)MEM(from); from++; n--; }
  for (; n >= 4; n -= 4, to += 4, from += 4) *(u32 *)to = *(volatile u32 *)MEM(from);
  while (n--) *to++ = *(volatile u8 *)MEM(from++);
}

/* In a window: which mode, from the registers.  Games change them without the BIOS. */
static int look(void) {
  const u8 c7 = cr(7), c9 = cr(9), g6 = gr(6), s4 = sr(4);
  const u32 lines = 1u + (cr(0x12) | (c7 & 2u) << 7 | (c7 & 0x40u) << 3);
  const u32 tall = 1u + (c9 & 31u), twice = c9 & 0x80u ? 2 : 1;
  u32 lc = cr(0x18) | (c7 & 0x10u) << 4 | (c9 & 0x40u) << 3;
  memset(&v, 0, sizeof v);
  if (m->vesa) {
    v.w = m->v_w; v.h = m->v_h; v.pitch = m->v_pitch; v.mem = m->v_phys; v.start = m->v_start;
    if (m->v_bpp != 8 || !(m->v_attr & 0x80) || !v.mem || v.w > WIDE || !v.h) { m->not_shown = m->vesa; return 0; }
    v.kind = PG_K_VESA;
    v.split = ~0u;
    return 1;
  }
  v.w = 1u + cr(1);
  v.start = (u32)cr(0x0C) << 8 | cr(0x0D);
  v.pitch = (u32)cr(0x13) * 2;
  if (!v.pitch) return 0;
  v.mem = (g6 & 0x0C) == 0x0C ? 0xB8000 : (g6 & 0x0C) == 8 ? 0xB0000 : 0xA0000;
  if (!(g6 & 1)) {
    v.kind = PG_K_TEXT;
    v.h = lines / (tall * twice);
    if (v.mem == 0xA0000) return 0;     /* the font is being loaded */
    v.cursor = (u32)cr(0x0E) << 8 | cr(0x0F);
    v.shape = (u32)cr(0x0A) << 8 | cr(0x0B);
    if (tall > 1 && !(v.shape & 0x2000)) v.shape |= (tall - 1) << 16;
    v.split = ~0u;
    return v.w >= 40 && v.w <= 132 && v.h >= 12 && v.h <= 60;
  }
  if (v.mem == 0xB8000) {
    const u32 two = !(cr(0x17) & 1);    /* the odd rows are 8 KB behind */
    v.kind = gr5 & 0x20 ? PG_K_CGA4 : PG_K_CGA2;
    v.w *= 8;
    v.h = lines / (twice * tall) * (two ? tall : 1);
    if (v.kind == PG_K_CGA2 && v.w < 640) v.w = 640;
    v.split = two;                      /* here: that */
    v.h = 200;
    v.pitch = 80;
    return 1;
  }
  v.h = lines / (tall * twice);
  v.split = lc >= lines ? ~0u : (lc + 1) / (tall * twice);
  if (gr5 & 0x40) {
    v.w *= 4;
    if (s4 & 8) { v.kind = PG_K_LINEAR; v.start *= 4; v.pitch *= 4; }
    else v.kind = PG_K_MODEX;
    return v.w <= 400 && v.h && v.h <= 480;
  }
  v.kind = PG_K_PLANES;
  v.w *= 8;
  return v.w <= 640 && v.h && v.h <= 480;
}

static u32 row_at(u32 y) { return y >= v.split ? (y - v.split) * v.pitch : v.start + y * v.pitch; }

/* All planes, held still: it changes what the game would read and copy. */
static int read_planes(void) {
  const u32 n = v.kind == PG_K_MODEX ? v.w / 4 : v.w / 8;
  static u32 was;
  u32 p, y;
  if (was != (v.kind | v.w << 8 | v.h << 20)) { was = v.kind | v.w << 8 | v.h << 20; spare_known = 0; }
  for (p = 0; p < 4; p++) {
    for (y = 0; y < v.h;) {
      u32 k = 0;
      latches_save();
      outw(0x3CE, (u16)(4 | p << 8));
      for (; y < v.h && k < 8; y++, k++) {
        const u32 a = row_at(y) & 0xFFFFu;
        if (a + n <= 0x10000u) vread(plane[p] + y * n, v.mem + a, n);
        else {
          vread(plane[p] + y * n, v.mem + a, 0x10000u - a);
          vread(plane[p] + y * n + (0x10000u - a), v.mem, n - (0x10000u - a));
        }
      }
      if (y < v.h && !win_more()) return 0;
    }
    if (p < 3 && !win_more()) return 0;
  }
  return 1;
}

static u8 color16(unsigned i) { /* the DAC's number of one of the 16 */
  const u8 a = attr[i];
  return (u8)(attr[16] & 0x80 ? (a & 15) | (attr[20] & 15) << 4 : (a & 63) | (attr[20] & 12) << 4);
}
static u8 map16[16];

/* row y as DAC numbers */
static void get_row(u32 y, u8 *to) {
  u32 x;
  switch (v.kind) {
  case PG_K_LINEAR: {
    const u32 a = row_at(y) & 0x3FFFFu;
    if (a + v.w <= 0x10000u) vread(to, v.mem + a, v.w);
    else for (x = 0; x < v.w; x++) to[x] = *(volatile u8 *)MEM(v.mem + ((a + x) & 0xFFFFu));
    break;
  }
  case PG_K_VESA:
    vread(to, v.mem + row_at(y), v.w);
    break;
  case PG_K_MODEX: {
    const u32 n = v.w / 4;
    const u8 *a = plane[0] + y * n, *b = plane[1] + y * n, *c = plane[2] + y * n, *d = plane[3] + y * n;
    for (x = 0; x < n; x++, to += 4) { to[0] = a[x]; to[1] = b[x]; to[2] = c[x]; to[3] = d[x]; }
    break;
  }
  case PG_K_PLANES: {
    const u32 n = v.w / 8;
    const u8 *a = plane[0] + y * n, *b = plane[1] + y * n, *c = plane[2] + y * n, *d = plane[3] + y * n;
    for (x = 0; x < n; x++) {
      unsigned p = a[x], q = b[x], r = c[x], s = d[x], i;
      for (i = 0; i < 8; i++, p <<= 1, q <<= 1, r <<= 1, s <<= 1)
        *to++ = map16[(p >> 7 & 1) | (q >> 6 & 2) | (r >> 5 & 4) | (s >> 4 & 8)];
    }
    break;
  }
  default: { /* CGA */
    const u32 a = v.start * 2 + (v.split ? (y >> 1) * v.pitch + (y & 1 ? 0x2000 : 0) : y * v.pitch);
    u8 b[80];
    vread(b, v.mem + (a & 0x3FFFu) , 80);
    if (v.kind == PG_K_CGA4)
      for (x = 0; x < 320; x++) to[x] = map16[b[x >> 2] >> (6 - 2 * (x & 3)) & 3];
    else
      for (x = 0; x < 640; x++) to[x] = map16[b[x >> 3] >> (7 - (x & 7)) & 1];
  } }
}

/* To 320 pixels and at most 240 rows.  What has to go is the darker one: text and
   thin lines stay readable. */
static u32 squeeze(void) {
  const u32 rows = v.h <= PGFX_H ? v.h : PGFX_H, tall = v.h > PGFX_H;
  u32 y, x;
  for (y = 0; y < rows; y++) {
    u8 *d = px + y * PGFX_W;
    const u32 a = tall ? y * v.h / rows : y, b = tall ? (y + 1) * v.h / rows : y + 1;
    if (v.w == PGFX_W && !tall) { get_row(y, d); continue; }
    get_row(a, line[0]);
    if (b > a + 1) {
      get_row(a + 1, line[1]);
      for (x = 0; x < v.w; x++)
        if (light[line[1][x]] > light[line[0][x]]) line[0][x] = line[1][x];
    }
    if (v.w == PGFX_W) memcpy(d, line[0], PGFX_W);
    else if (v.w == 640) {
      const u8 *s = line[0];
      for (x = 0; x < PGFX_W; x++, s += 2) d[x] = light[s[1]] > light[s[0]] ? s[1] : s[0];
    } else for (x = 0; x < PGFX_W; x++) d[x] = line[0][x * v.w / PGFX_W];
  }
  return rows;
}

/* The characters 20h-7Eh in 3 by 7 pixels, one octal digit per row from the top
   (as in isa8888_picogfx.cpp): 80 columns have 4 pixels each here. */
static const u32 small[95] = {
    0, 02220200, 05500000, 05757500, 03636200, 05124500, 06675300, 02200000,
    01222100, 04222400, 0525000, 0272000, 0224, 070000, 0200, 01124400,
    07555700, 02622700, 06124700, 06121600, 05571100, 07461600, 03475700, 07124400,
    07575700, 07571600, 0202000, 0200224, 01242100, 0707000, 04212400, 07120200,
    02574300, 02575500, 06565600, 03444300, 06555600, 07464700, 07464400, 03455300,
    05575500, 07222700, 01115200, 05565500, 04444700, 05775500, 06555500, 02555200,
    06564400, 02556300, 06565500, 03421600, 07222200, 05555300, 05552200, 05577500,
    05525500, 05522200, 07124700, 06444600, 04421100, 03111300, 02500000, 07,
    04200000, 0635700, 04655600, 0344300, 01355300, 0356300, 01272200, 0355316,
    04655500, 02022200, 01011152, 04566500, 06222700, 0777500, 0655500, 0255200,
    0655644, 0355311, 0344400, 0363600, 02722300, 0555300, 0557200, 0577700,
    0522500, 0555316, 0736700, 03262300, 02222222, 06232600, 0360000,
};
static u8 font[256][8];                 /* the BIOS's 8 by 8 */

static u32 text(void) {
  const u32 cw = v.w <= 40 ? 8 : 4, cols = v.w < PGFX_W / cw ? v.w : PGFX_W / cw;
  const u32 ch = v.h <= 30 ? 8 : 4;     /* 25 and 30 rows; 43, 50 and 60 are very small */
  const u32 rows = v.h * ch > PGFX_H ? PGFX_H / ch : v.h;
  const u8 blink = attr[16] & 8 ? 7 : 15;
  const u32 on = (us(tsc()) >> 18) & 1; /* four changes a second */
  static u8 cells[264];
  u32 y, x, i, j;
  for (y = 0; y < rows; y++) {
    const u32 a = (v.start + y * v.pitch) * 2;
    vread(cells, v.mem + (a & 0x7FFFu), cols * 2);
    for (x = 0; x < cols; x++) {
      const u8 c = cells[x * 2], at = cells[x * 2 + 1];
      const u8 fg = map16[at & 15], bg = map16[at >> 4 & blink];
      u8 *d = px + (y * PGFX_W * ch) + x * cw;
      const u32 s = c >= 32 && c < 127 ? small[c - 32] : 0;
      for (j = 0; j < ch; j++, d += PGFX_W) {
        u32 bits;                       /* the left pixel on top of cw */
        if (cw == 8) bits = ch == 8 ? font[c][j] : font[c][j * 2] | font[c][j * 2 + 1];
        else if (ch == 8 && c >= 32 && c < 127) bits = j < 7 ? (s >> (3 * (6 - j)) & 7u) << 1 : 0;
        else {
          const u8 w = (u8)(ch == 8 ? font[c][j] : font[c][j * 2] | font[c][j * 2 + 1]);
          bits = (w >> 4 & 8) | (w >> 3 & 4) | (w >> 2 & 2) | (w >> 1 & 1);
          bits |= (w >> 3 & 8) | (w >> 2 & 4) | (w >> 1 & 2) | (w & 1);
        }
        for (i = 0; i < cw; i++) d[i] = bits >> (cw - 1 - i) & 1 ? fg : bg;
      }
      if (on && !(v.shape & 0x2000) && v.start + y * v.pitch + x == v.cursor) {
        const u32 tall = v.shape >> 16, top = (v.shape >> 8 & 31) * ch / (tall + 1), end = (v.shape & 31) * ch / (tall + 1);
        for (j = top; j <= end && j < ch; j++) memset(px + (y * ch + j) * PGFX_W + x * cw, fg, cw);
      }
    }
    if (cols * cw < PGFX_W)
      for (j = 0; j < ch; j++) memset(px + (y * ch + j) * PGFX_W + cols * cw, map16[0], PGFX_W - cols * cw);
  }
  return rows * ch;
}

/* The picture: px, pal and its rows, or 0 for none. */
static u32 picture(void) {
  unsigned i;
  const u32 shift = m->dac_bits == 8 ? 0 : 2;
  if (!win_open()) return 0;
  if (!look()) { win_close(); return 0; }
  m->kind = v.kind; m->w = v.w; m->h = v.h;
  if (v.kind < PG_K_LINEAR) read_attr();
  if ((v.kind == PG_K_PLANES || v.kind == PG_K_MODEX) && !read_planes()) return 0;
  if (!read_dac()) return 0;
  win_close();
  for (i = 0; i < 256; i++) {
    const u32 r = (u32)rgb[i * 3] << shift & 255, g = (u32)rgb[i * 3 + 1] << shift & 255, b = (u32)rgb[i * 3 + 2] << shift & 255;
    pal[i] = (u16)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
    light[i] = (u8)((r + 2 * g + b) >> 2);
  }
  for (i = 0; i < 16; i++) map16[i] = color16(i);
  if (v.kind == PG_K_CGA2) map16[1] = color16(15), map16[0] = color16(0);
  return v.kind == PG_K_TEXT ? text() : squeeze();
}

/* Reads of 16 bytes are four times as fast, if this video card gives the same. */
static void try_wide(void) {
  static u8 a[4096], b[4096];
  u32 t, i;
  m->wide = 0;
  t = tsc();
  for (i = 0; i < 4; i++) vread(a, 0xB8000, sizeof a);
  m->read4_us = since(t);
  if (!has_sse2) return;
  m->wide = 1;
  t = tsc();
  for (i = 0; i < 4; i++) vread(b, 0xB8000, sizeof b);
  m->read16_us = since(t);
  m->wide = 0;
  vread(a, 0xB8000, sizeof a);
  if (!memcmp(a, b, sizeof a)) m->wide = 1;
}

static void add_ms(volatile u32 *to, u32 *rest, u32 n) {
  *rest += n;
  *to += *rest / 1000u;
  *rest %= 1000u;
}

void core_main(u32 where);
#pragma aux core_main "*_" parm [eax];
void core_main(u32 where) {
  int was_off = 0;
  here = where;
  m = mailbox;
  mult = m->us_mult;
  base = m->port;
  memcpy(font, MEM(m->font), sizeof font);  /* where the loader has put it */
  last_card = tsc();
  m->why = check();
  if (stopped) return;
  if (m->why != PG_OK) { m->state = PG_REFUSED; return; }
  try_wide();
  m->state = PG_RUNS;
  while (!stopped) {
    u32 t0, t1, t2, n, rows;
    if (m->off) {
      if (!was_off) wr(R_CONTROL, C_NO_WATCH);
      was_off = 1;
      wait_us(1000);
      continue;
    }
    if (was_off) { was_off = 0; code.k.rows = 0; wr(R_CONTROL, C_WATCH); }
    t0 = tsc();
    rows = picture();
    win_close();
    alive();
    if (!rows) { wait_us(2000); continue; }
    t1 = tsc();
    n = gfx_code(&code, out, px, pal, rows, rows != PGFX_H);
    if (!n) { wait_us(3000); continue; }
    t2 = tsc();
    if (send(n)) {
      m->shown++;
      m->bytes += n;
      in_row = 0;
      add_ms(&m->read_ms, &ms_read, us(t1 - t0));
      add_ms(&m->pack_ms, &ms_pack, us(t2 - t1));
      add_ms(&m->bus_ms, &ms_bus, since(t2));
      if (noisy >= RESENT_MAX && speed > SPEED_LAST) set_speed(speed - 1);
      continue;
    }
    if (stopped) return;
    m->errors++;
    code.k.rows = 0;                    /* the next picture is a whole one */
    if (reset_card() && wire && speed > SPEED_LAST) set_speed(speed - 1);
    if (++in_row >= 5) {
      wr(R_CONTROL, C_NO_WATCH);
      m->state = PG_LOST;
      return;
    }
  }
}
