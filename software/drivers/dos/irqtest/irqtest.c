/* SPDX-License-Identifier: MIT */
/*
 * irqtest - does an ISA card's interrupt reach the PC as a real one?
 *
 * The rev 0 ISA8888 card has no interrupt line.  A small board (one transistor
 * per ISA IRQ) pulls PCI INTA# low while a card holds its IRQ up.  This program
 * makes a card raise its IRQ and follows it:
 *
 *   1. the interrupt controller's request lines, with nothing unmasked: which
 *      IRQ comes up with the card's, and does it go away again
 *   2. on an Intel chipset, which PIRQ line it is.  Windows numbers its
 *      interrupts by these: PIRQA is 16, PIRQB 17 and so on
 *   3. a real interrupt handler, many times over
 *
 * Run `it8dos setup` first (irqtest.bat does).  Real mode only.
 *
 * Bus rules kept here: a read between any two writes to a card, no DMA, and no
 * PCI config access to the IT8888.  Everything changed in the chipset (PIRQ
 * routing, 4D0h/4D1h, the interrupt masks, the vector) is put back.
 *
 *   irqtest [ne2k] [fdc] [gus] [n=<interrupts>] [a=<port block>]
 */
#include <conio.h>
#include <dos.h>
#include <i86.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

extern unsigned read_msw(void);
#pragma aux read_msw = 0x0F 0x01 0xE0 value [ax];
extern u32 in32(u16 port);
#pragma aux in32 = 0x66 0xED "mov dx,ax" "db 66h,0C1h,0E8h,10h" "xchg ax,dx" parm [dx] value [dx ax] modify [ax dx];
extern void out32(u16 port, u16 lo, u16 hi);
#pragma aux out32 = "db 66h,0C1h,0E1h,10h" "mov cx,ax" "db 66h,8Bh,0C1h" "db 66h,0EFh" parm [dx] [ax] [cx] modify [ax cx];

/* ---- output, kept on disk line by line in case the PC stops ---- */

static FILE *lg;

static void say(const char *f, ...) {
  va_list a;
  va_start(a, f);
  vprintf(f, a);
  va_end(a);
  putchar('\n');
  if (lg) {
    va_start(a, f);
    vfprintf(lg, f, a);
    va_end(a);
    fputc('\n', lg);
    fflush(lg);
    fsync(fileno(lg));
  }
}

/* ---- time: PIT counter 0 in mode 2, 1.193182 MHz.  Works with interrupts off ---- */

static u16 pit(void) {
  u8 lo, hi;
  outp(0x43, 0x00);
  lo = (u8)inp(0x40);
  hi = (u8)inp(0x40);
  return (u16)(0u - (lo | ((u16)hi << 8)));
}
static void pit_mode(u8 m) {
  _disable();
  outp(0x43, m);
  outp(0x40, 0);
  outp(0x40, 0);
  _enable();
}
typedef struct tmr { u16 last; u32 n; } tmr;
static void t_start(tmr *t) { t->last = pit(); t->n = 0; }
static u32 t_us(tmr *t) {          /* call at least every 50 ms */
  u16 now = pit();
  t->n += (u16)(now - t->last);
  t->last = now;
  return t->n - t->n / 6u + t->n / 211u;   /* x 0.8381 */
}
static void wait_us(u32 us) {
  tmr t;
  t_start(&t);
  while (t_us(&t) < us) ;
}

/* ---- the interrupt controllers ---- */

static u16 irr(void) {
  outp(0x20, 0x0A);
  outp(0xA0, 0x0A);
  /* IRQ 0-2 are the timer, the keyboard and the cascade */
  return (u16)((inp(0x20) | ((u16)inp(0xA0) << 8)) & 0xFFF8u);
}
static u16 irr_or(u32 us) {
  tmr t;
  u16 v = 0;
  t_start(&t);
  do v |= irr(); while (t_us(&t) < us);
  return v;
}
static u16 irr_and(u32 us) {
  tmr t;
  u16 v = 0xFFFFu;
  t_start(&t);
  do v &= irr(); while (t_us(&t) < us);
  return v;
}
static u16 imr(void) { return (u16)(inp(0x21) | ((u16)inp(0xA1) << 8)); }
static void imr_set(u16 v) { outp(0x21, (u8)v); outp(0xA1, (u8)(v >> 8)); }

static const char *irq_list(u16 m) {
  static char b[64];
  int i;
  b[0] = 0;
  for (i = 3; i < 16; ++i)
    if (m & (1u << i))
      sprintf(b + strlen(b), " %d", i);
  return b[0] ? b + 1 : "none";
}

/* ---- PCI config, for the chipset's ISA bridge only ---- */

static u8 lpc_dev = 0xFF, lpc_n;
static u8 lpc_reg(int i) { return (u8)(i < 4 ? 0x60 + i : 0x64 + i); }   /* PIRQA-D 60h-63h, E-H 68h-6Bh */

static void cfg_at(u8 dev, u8 off) { out32(0xCF8, (u16)(((u16)dev << 11) | (off & 0xFCu)), 0x8000u); }
static u32 cfg_r32(u8 dev, u8 off) { cfg_at(dev, off); return in32(0xCFC); }
static u8 cfg_r8(u8 dev, u8 off) { cfg_at(dev, off); return (u8)inp((u16)(0xCFC + (off & 3u))); }
static void cfg_w8(u8 dev, u8 off, u8 v) { cfg_at(dev, off); outp((u16)(0xCFC + (off & 3u)), v); }

static void lpc_find(void) {
  u8 d;
  u32 id;
  for (d = 0; d < 32; ++d) {
    id = cfg_r32(d, 0);
    if ((u16)id == 0x8086u && (cfg_r32(d, 8) >> 16) == 0x0601u) {
      lpc_dev = d;
      lpc_n = d == 0x1F ? 8 : 4;
      say("Chipset: Intel ISA bridge 0:%02X.0, device %04X", d, (unsigned)(id >> 16));
      return;
    }
  }
  say("Chipset: no Intel ISA bridge, so the PIRQ line can't be found here");
}

/* ---- the cards ---- */

static u16 alias = 0x8000u;
static u16 ne_base, fd_base, gu_base;

static u8 rd(u16 p) { return (u8)inp(p); }

typedef struct card {
  const char *name;
  int (*find)(void);        /* the simple check: 1 = passed, 0 = failed, -1 = nothing there.  Leaves the IRQ low */
  void (*raise)(void);      /* start what ends in an interrupt */
  int (*pending)(void);     /* does the card itself say it wants an interrupt */
  void (*clear)(void);      /* let go; ends with a read */
  void (*quiet)(void);
} card;

/* NE2000: a remote read of two bytes of its own RAM ends in "remote DMA done".
   Loopback and monitor mode, so nothing goes on the wire. */
static void ne_w(u8 r, u8 v) {
  (void)rd((u16)(ne_base + 7));
  outp((u16)(ne_base + r), v);
}
static int ne_rtl;
static void ne_quiet(void) {
  ne_w(0x0F, 0);
  ne_w(0x07, 0xFF);
  ne_w(0x00, 0x21);
  (void)rd((u16)(ne_base + 7));
}
static void ne_remote(u8 bytes, u8 cmd) {
  ne_w(0x00, 0x22);
  ne_w(0x0A, bytes);
  ne_w(0x0B, 0);
  ne_w(0x08, 0);
  ne_w(0x09, 0x40);
  ne_w(0x00, cmd);
}
static int ne_find(void) {
  u8 v, a, b, p;
  unsigned i, bad = 0;
  tmr t;
  v = rd(ne_base);
  if (v == 0xFF) {
    say("  nothing answers (its first register reads FF)");
    return -1;
  }
  a = rd((u16)(ne_base + 0x0A));
  b = rd((u16)(ne_base + 0x0B));
  outp(ne_base, 0x21);
  if ((v = rd(ne_base)) != 0x21 && v != 0x23) {
    say("  wrote 21, read back %02X: not an NE2000, or a bad contact", v);
    return 0;
  }
  ne_rtl = a == 0x50 && b == 0x70;
  v = rd((u16)(ne_base + 0x1F));
  outp((u16)(ne_base + 0x1F), v);
  t_start(&t);
  while (!(rd((u16)(ne_base + 7)) & 0x80u) && t_us(&t) < 500000ul) ;
  ne_w(0x00, 0x21);
  ne_w(0x0E, 0x48);
  ne_w(0x0C, 0x20);
  ne_w(0x0D, 0x02);
  ne_quiet();
  for (p = 0; p < 2; ++p) {          /* 64 bytes of its RAM, two patterns, written and read back */
    ne_remote(64, 0x12);
    for (i = 0; i < 64; ++i)
      ne_w(0x10, (u8)((i * 37u) ^ (p ? 0xAAu : 0x55u)));
    wait_us(100);
    ne_remote(64, 0x0A);
    for (i = 0; i < 64; ++i)
      if (rd((u16)(ne_base + 0x10)) != (u8)((i * 37u) ^ (p ? 0xAAu : 0x55u)))
        bad++;
  }
  ne_quiet();
  say("  buffer RAM: %u of 128 bytes wrong", bad);
  if (ne_rtl) {
    static const u8 num[8] = { 9, 3, 4, 5, 10, 11, 12, 15 };
    ne_w(0x00, 0xE1);
    v = rd((u16)(ne_base + 4));
    a = rd((u16)(ne_base + 1));
    ne_w(0x00, 0x21);
    (void)rd((u16)(ne_base + 7));
    say("  Realtek RTL8019: its IRQ output is %s, set to IRQ %d%s", v & 0x80 ? "on" : "OFF", num[(v >> 4) & 7],
        a == 0xFF ? " (not readable)" : "");
  }
  return bad == 0;
}
static void ne_raise(void) {
#ifndef SIM_DEAD
  ne_w(0x0F, 0x40);
#endif
  ne_remote(2, 0x0A);
  (void)rd((u16)(ne_base + 0x10));
  (void)rd((u16)(ne_base + 0x10));
}
static int ne_pending(void) { return (rd((u16)(ne_base + 7)) & 0x40u) != 0; }
static void ne_clear(void) {
#ifdef SIM_STUCK                     /* test builds only: a card that never lets go, or never raises its IRQ */
  static unsigned n;
  if (++n > 8) return;
#endif
  ne_w(0x07, 0x40);
  (void)rd((u16)(ne_base + 7));
}

/* The floppy controller: a reset ends in an interrupt; four SENSE INTERRUPTs clear it. */
#ifndef FD_GAP
#define FD_GAP 4   /* the read between writes: the status register.  In QEMU that ends the reset: test builds use 2 */
#endif
static volatile int fd_up;
static void fd_dor(u8 v) {
  (void)rd((u16)(fd_base + FD_GAP));
  outp((u16)(fd_base + 2), v);
  (void)rd((u16)(fd_base + FD_GAP));
}
static int fd_wait(u8 want) {        /* RQM with the wanted direction bit */
  tmr t;
  t_start(&t);
  while ((rd((u16)(fd_base + 4)) & 0xC0u) != want)
    if (t_us(&t) > 5000ul)
      return 0;
  return 1;
}
static void fd_quiet(void) { fd_dor(0x00); fd_up = 0; }
static void fd_clear(void) {
  int i;
  for (i = 0; i < 4; ++i) {
    if (!fd_wait(0x80))
      break;
    outp((u16)(fd_base + 5), 0x08);
    if (!fd_wait(0xC0))
      break;
    if ((rd((u16)(fd_base + 5)) & 0xC0u) == 0x80u)   /* nothing left to report */
      break;
    if (fd_wait(0xC0))
      (void)rd((u16)(fd_base + 5));
  }
  (void)rd((u16)(fd_base + 4));
  fd_up = 0;
}

static int fd_find(void) {
  u8 m0, m1, ver = 0;
  tmr t;
  m0 = rd((u16)(fd_base + 4));
  fd_dor(0x00);
  wait_us(2000);
  fd_dor(0x04);                      /* out of reset, its IRQ output still off */
  t_start(&t);
  while ((m1 = rd((u16)(fd_base + 4))) != 0x80 && t_us(&t) < 250000ul) ;
  if (m0 == 0xFF && m1 == 0xFF) {
    say("  nothing answers (3F4h reads FF)");
    return -1;
  }
  if (m1 != 0x80) {
    say("  3F4h reads %02X after a reset, not 80: a bad contact?", m1);
    return 0;
  }
  fd_clear();                        /* the reset's four results */
  if (fd_wait(0x80)) {
    outp((u16)(fd_base + 5), 0x10);  /* VERSION */
    if (fd_wait(0xC0))
      ver = rd((u16)(fd_base + 5));
  }
  (void)rd((u16)(fd_base + 4));
  fd_quiet();
  say("  its VERSION command answers %02X%s", ver, ver == 0x90 ? " (enhanced controller)" : ver == 0x80 ? " (basic controller)" : "");
  return ver == 0x90 || ver == 0x80;
}
static void fd_raise(void) {
  fd_dor(0x08);
  wait_us(50);
  fd_up = 1;                         /* before the write: the interrupt can come during it */
  fd_dor(0x0C);
  wait_us(5000);                     /* a basic controller says ready first and raises its IRQ a few ms later */
}
static int fd_pending(void) { return fd_up && fd_wait(0x80); }
/* Gravis Ultrasound (a PicoGUS in GUS mode): timer 1, about 1 ms. */
static void gu_w(u16 off, u8 v) {
  (void)rd((u16)(gu_base + 6));
  outp((u16)(gu_base + off), v);
}
static void gu_reg(u8 r, u8 v) { gu_w(0x103, r); gu_w(0x105, v); }
static void gu_poke(u8 at, u8 v) {
  gu_w(0x103, 0x43);
  (void)rd((u16)(gu_base + 6));
  outpw((u16)(gu_base + 0x104), at);
  gu_reg(0x44, 0);
  gu_w(0x107, v);
}
static u8 gu_peek(void) { (void)rd((u16)(gu_base + 6)); return rd((u16)(gu_base + 0x107)); }
static void gu_quiet(void) {
  gu_reg(0x45, 0);
  gu_w(8, 4);
  gu_w(9, 0x60);
  gu_w(9, 0x80);
  (void)rd((u16)(gu_base + 6));
}
static int gu_find(void) {
  u8 a, b;
  gu_reg(0x4C, 0);
  wait_us(1000);
  gu_reg(0x4C, 1);
  wait_us(1000);
  gu_poke(0x40, 0x55);
  a = gu_peek();
  gu_poke(0x40, 0xAA);
  b = gu_peek();
  say("  its RAM: wrote 55 AA, read %02X %02X", a, b);
  if (a == 0xFF && b == 0xFF)
    return -1;
  if (a != 0x55 || b != 0xAA)
    return 0;
  gu_w(0, 0x0B);                     /* IRQ and DMA outputs on, line in and out off */
  gu_reg(0x4C, 5);                   /* running, interrupts on, DAC off */
  gu_quiet();
  return 1;
}
static void gu_raise(void) {
  gu_reg(0x46, 0xF4);
  gu_reg(0x45, 0x04);
  gu_w(8, 4);
  gu_w(9, 0x01);
  (void)rd((u16)(gu_base + 6));
}
static int gu_pending(void) { return (rd((u16)(gu_base + 6)) & 0x04u) != 0; }
static void gu_clear(void) { gu_quiet(); }

static const card cards[3] = {
  { "ne2k", ne_find, ne_raise, ne_pending, ne_clear, ne_quiet },
  { "fdc", fd_find, fd_raise, fd_pending, fd_clear, fd_quiet },
  { "gus", gu_find, gu_raise, gu_pending, gu_clear, gu_quiet },
};
static const char *title[3] = { "NE2000 at 300h", "floppy controller at 3F0h", "Gravis Ultrasound at 240h" };

static int wait_pending(const card *c) {
  tmr t;
  t_start(&t);
  while (!c->pending())
    if (t_us(&t) > 40000ul)
      return 0;
  return 1;
}

/* ---- 3: a real handler ---- */

static const card *hc;
static int h_irq;
static volatile u32 h_hits, h_extra;
static volatile u16 h_at;
static volatile int h_storm;
static u32 h_max;                    /* the card never lets go: more than this is a runaway */

static void __interrupt __far handler(void) {
  u8 bit = (u8)(1u << (h_irq & 7));
  u16 mp = h_irq < 8 ? 0x21 : 0xA1;
  h_at = pit();
  if (hc->pending()) {
    h_hits++;
    hc->clear();
    if (h_hits > h_max) {
      outp(mp, inp(mp) | bit);
      h_storm = 1;
    }
  } else if (++h_extra > 2000ul) {
    outp(mp, inp(mp) | bit);         /* somebody holds the line: stop here */
    h_storm = 1;
  }
  if (h_irq >= 8)
    outp(0xA0, 0x20);
  outp(0x20, 0x20);
}

static int run_handler(const card *c, int irq, u32 want) {
  void (__interrupt __far *old)();
  int vec = irq < 8 ? 8 + irq : 0x70 + irq - 8;
  u16 mask, bit = (u16)(1u << irq), t0;
  u32 i, lost = 0, stuck = 0, sum = 0, worst = 0, us;
  tmr t;

  hc = c;
  h_irq = irq;
  h_hits = h_extra = 0;
  h_storm = 0;
  h_max = 1000;
  mask = imr();
  old = _dos_getvect(vec);
  _dos_setvect(vec, handler);
  _disable();
  imr_set((u16)(mask & ~bit & (irq >= 8 ? ~4u : 0xFFFFu)));
  _enable();
  for (i = 0; i < want && !h_storm && lost < 20 && stuck < 20; ++i) {
    u32 was = h_hits;
    h_max = was + 1000;
    /* the time runs from just before the last access that starts it; the
       GUS's and the floppy controller's own delay is in it too */
    t0 = pit();
    c->raise();
    t_start(&t);
    while (h_hits == was && !h_storm && t_us(&t) < 50000ul) ;
    if (h_hits == was) {
      lost++;
      c->clear();
      continue;
    }
    us = (u32)(u16)(h_at - t0);
    us = us - us / 6u;
    sum += us;
    if (us > worst) worst = us;
    t_start(&t);
    while ((irr() & bit) && t_us(&t) < 5000ul) ;
    if (irr() & bit)
      stuck++;
    if (kbhit()) {
      getch();
      say("  stopped by a key");
      ++i;
      break;
    }
  }
  _disable();
  imr_set(mask);
  _enable();
  _dos_setvect(vec, old);
  say("  IRQ %d handler: %lu of %lu interrupts arrived, %lu extra ones, line left active %lu times", irq, h_hits, i,
      h_extra, stuck);
  if (h_hits)
    say("  from the first card access to the handler: %lu us on average, %lu us at most", sum / h_hits, worst);
  if (h_storm)
    say("  STOPPED: the interrupt comes again and again and does not clear");
  return h_hits == i && i && !stuck && !h_storm;
}

/* ---- 1 and 2 ---- */

typedef struct routes { u8 r[8]; u8 e0, e1; } routes;

static void routes_save(routes *s) {
  int i;
  for (i = 0; i < lpc_n; ++i)
    s->r[i] = cfg_r8(lpc_dev, lpc_reg(i));
  s->e0 = (u8)inp(0x4D0);
  s->e1 = (u8)inp(0x4D1);
}
static void routes_put(const routes *s) {
  int i;
  for (i = 0; i < lpc_n; ++i)
    cfg_w8(lpc_dev, lpc_reg(i), s->r[i]);
  outp(0x4D0, s->e0);
  outp(0x4D1, s->e1);
}
/* only PIRQ `n` connected, to `irq` as a level interrupt */
static void routes_one(const routes *s, int n, int irq) {
  int i;
  for (i = 0; i < lpc_n; ++i)
    cfg_w8(lpc_dev, lpc_reg(i), i == n ? (u8)irq : 0x80);
  outp(0x4D1, s->e1 | (1u << (irq - 8)));
}
static u8 pirq_lines(const routes *s, int irq) {
  u8 v = 0;
  int i;
  for (i = 0; i < lpc_n; ++i) {
    routes_one(s, i, irq);
    wait_us(20);
    if (irr_and(50) & (1u << irq))
      v |= (u8)(1u << i);
  }
  return v;
}

static int one(int k, u32 want) {
  const card *c = &cards[k];
  routes s;
  u16 base, up, down, mask;
  u8 q0 = 0, q1 = 0;
  int i, irq = 0, pirq = -1, pend, ok, test_irq = 11, forced = 0, have = 0;

  say("");
  say("%s: the interrupt", title[k]);

  _disable();
  mask = imr();
  base = irr_or(2000);
  c->raise();
  pend = wait_pending(c);
  wait_us(500);
  up = irr_and(500);
  c->clear();
  wait_us(500);
  down = irr_or(500);
  _enable();
  if (!pend) {
    say("  the card does not say that it wants an interrupt: nothing to test");
    c->quiet();
    return 0;
  }
  up &= (u16)~base;
  say("  request lines: before: %s", irq_list(base));
  say("                 new with the card's interrupt: %s", irq_list(up));
  if (up & down)
    say("                 STILL active after the card let go: %s", irq_list((u16)(up & down)));
  for (i = 15; i > 2; --i)
    if (up & (1u << i))
      irq = i;

  if (lpc_dev != 0xFF) {
    routes_save(&s);
    /* an IRQ that the BIOS gave to PCI already.  It may be unmasked (a BIOS can leave
       almost everything unmasked): interrupts are off during the search */
    for (i = lpc_n - 1; i >= 0; --i)
      if (!(s.r[i] & 0x80) && (s.r[i] & 15) >= 9 && (s.r[i] & 15) != 13) {
        test_irq = s.r[i] & 15;
        have = 1;
      }
    if (have || (mask & (1u << test_irq))) {
      _disable();
      q0 = pirq_lines(&s, test_irq);
      routes_put(&s);
      c->raise();
      (void)wait_pending(c);
      wait_us(500);
      q1 = pirq_lines(&s, test_irq);
      routes_put(&s);
      c->clear();
      wait_us(500);
      _enable();
      for (i = lpc_n - 1; i >= 0; --i)
        if ((q1 & ~q0) & (1u << i))
          pirq = i;
      if (pirq >= 0)
        say("  it arrives on PIRQ%c, which the BIOS %s", 'A' + pirq,
            s.r[pirq] & 0x80 ? "connects to no IRQ" : "connects to an IRQ");
      else
        say("  no PIRQ line follows the card (active before %02X, with the card %02X)", q0, q1);
    } else
      say("  PIRQ search skipped: IRQ %d is in use", test_irq);
  }

  if (!irq && pirq >= 0) {           /* the BIOS left it open: connect it for step 3 */
    irq = test_irq;
    forced = 1;
    _disable();
    routes_one(&s, pirq, irq);
    _enable();
    say("  connected to IRQ %d for this test", irq);
  }
  if (!irq) {
    say("  RESULT %s: the card wants an interrupt, but nothing arrives.", c->name);
    say("  Check this IRQ's jumper, JP0, the transistor and the wire to A6.");
    c->quiet();
    return 0;
  }
  /* a level interrupt is a PCI one: it can be borrowed even if it is unmasked.  An
     unmasked edge one belongs to something on the board. */
  if (!forced && !(mask & (1u << irq)) && !((inp(irq < 8 ? 0x4D0 : 0x4D1) >> (irq & 7)) & 1)) {
    say("  IRQ %d is in use by something else: no handler test", irq);
    ok = 0;
  } else
    ok = run_handler(c, irq, want);
  if (forced) {
    _disable();
    routes_put(&s);
    _enable();
  }
  c->quiet();
  if (pirq >= 0)
    say("  RESULT %s: %s. DOS: IRQ %d. Windows: interrupt %d (PIRQ%c).", c->name,
        ok ? "HARDWARE INTERRUPTS WORK" : "arrives, but not cleanly", irq, 16 + pirq, 'A' + pirq);
  else
    say("  RESULT %s: %s. DOS: IRQ %d.", c->name, ok ? "HARDWARE INTERRUPTS WORK" : "arrives, but not cleanly", irq);
  return ok;
}

int main(int argc, char **argv) {
  u32 want = 1000;
  u16 ne = 0;
  int i, k, pick = 0, found = 0, seen = 0, good = 0;

  for (i = 1; i < argc; ++i) {
    for (k = 0; k < 3 && stricmp(argv[i], cards[k].name); ++k) ;
    if (k < 3) pick |= 1 << k;
    else if (!strnicmp(argv[i], "n=", 2)) want = strtoul(argv[i] + 2, NULL, 10);
    else if (!strnicmp(argv[i], "a=", 2)) alias = (u16)strtoul(argv[i] + 2, NULL, 16);
    else if (!strnicmp(argv[i], "ne=", 3)) ne = (u16)strtoul(argv[i] + 3, NULL, 16);   /* any port, for an emulator */
    else {
      puts("irqtest [ne2k] [fdc] [gus] [n=<interrupts>] [a=<port block, 8000>]");
      return 1;
    }
  }
  if (!want) want = 1;
  if (!pick) pick = 7;
  if (read_msw() & 1u) {
    puts("This DOS runs in protected mode (EMM386, JEMM or a Windows DOS box): boot without it.");
    return 2;
  }
  lg = fopen("IRQTEST.LOG", "w");
  ne_base = ne ? ne : (u16)(alias + 0x300u);
  /* 83F0h is one of the IT8888's own DMA windows: the setup puts 3F0h at 87F0h
     (isa8888_setup_port) */
  fd_base = (u16)(alias ? alias + 0x7F0u : 0x3F0u);
  gu_base = (u16)(alias + 0x240u);
  say("irqtest: from the ISA card's IRQ to a real PC interrupt (" __DATE__ ")");
  lpc_find();
  if (lpc_dev != 0xFF) {
    char b[80];
    b[0] = 0;
    for (i = 0; i < lpc_n; ++i) {
      u8 r = cfg_r8(lpc_dev, lpc_reg(i));
      if (r & 0x80) sprintf(b + strlen(b), " %c=off", 'A' + i);
      else sprintf(b + strlen(b), " %c=IRQ%d", 'A' + i, r & 15);
    }
    say("BIOS routing of the PIRQ lines:%s", b);
  }
  say("Masked IRQs: %s", irq_list(imr()));
#ifdef SIM_OPEN                      /* test builds: a BIOS that leaves everything but 6 and 7 unmasked */
  imr_set(0x00C0);
#endif
  pit_mode(0x34);
  say("");
  say("STEP 1: does each card work at all?");
  for (k = 0; k < 3; ++k)
    if (pick & (1 << k)) {
      int r;
      say("%s", title[k]);
      r = cards[k].find();
      say("  %s: %s", cards[k].name, r > 0 ? "PASS" : r < 0 ? "NOT THERE" : "FAIL");
      if (r <= 0) pick &= ~(1 << k);
      if (r >= 0) found++;
    }
  if (found) {
    say("");
    say("STEP 2: interrupts, with the cards that passed");
  }
  for (k = 0; k < 3; ++k)
    if (pick & (1 << k)) {
      int r = one(k, want);
      if (r >= 0) seen++;
      if (r > 0) good++;
    }
  pit_mode(0x36);
  say("");
  if (!found)
    say("No card answered. Was \"it8dos setup\" run after this power-on?");
  else
    say("%d of %d tested cards work by hardware interrupt.", good, seen);
  if (lg) fclose(lg);
  return seen && good == seen ? 0 : 3;
}
