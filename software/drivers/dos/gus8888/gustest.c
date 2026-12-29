/* SPDX-License-Identifier: MIT */
/*
 * gustest - a GUS from a real-mode program: DRAM, 100 DMA uploads with their
 * interrupts, every fifth byte of ten uploads read back, one second of timer 1.
 * One line at the end, PASS or FAIL; exit code 0 or 5.
 *
 * It uses ports, DMA chip and interrupt the way a DOS game does, so on an
 * ISA8888 it needs gus8888 with JEMMEX and QPIEMU, and it works on a PC with
 * a GUS of its own too.  Card at 240h, IRQ 5, DMA 1.
 *
 * gustest2.exe (-dPM16, small model, with pm16.asm) goes on as a 16-bit
 * protected-mode program, like a game with a 16-bit DOS extender: for gus16.
 */
#include <conio.h>
#include <dos.h>
#include <stdio.h>

#ifdef PM16
#include "pm16.h"
#define MODE "16-bit prot. GUS test "
#define GETVECT pm16_getvect
#define SETVECT(v, p) pm16_setvect(v, (void __far *)(p))
#else
#define MODE "real-mode GUS test    "
#define GETVECT _dos_getvect
#define SETVECT(v, p) _dos_setvect(v, (void (__interrupt __far *)(void))(p))
#endif

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

#define BASE    0x240
#define VEC     13        /* IRQ 5 */
#define UPLOADS 100u
#define BYTES   512u

static void wr8(u8 reg, u8 v) { outp(BASE + 0x103, reg); outp(BASE + 0x105, v); }
static void wr16(u8 reg, u16 v) { outp(BASE + 0x103, reg); outpw(BASE + 0x104, v); }
static u8 rd8(u8 reg) { outp(BASE + 0x103, reg); return (u8)inp(BASE + 0x105); }
static void at(u32 a) { wr16(0x43, (u16)a); wr8(0x44, (u8)(a >> 16)); }
static void poke8(u32 a, u8 v) { at(a); outp(BASE + 0x107, v); }
static u8 peek8(u32 a) { at(a); return (u8)inp(BASE + 0x107); }

static volatile u16 irqs, tcs, timers;
static void __far *old_isr;
#ifdef PM16
static void isr(void) {
#else
static void __interrupt __far isr(void) {
#endif
  u8 s = (u8)inp(BASE + 6);
  irqs++;
  if (s & 0x80) {
    (void)rd8(0x41);
    tcs++;
  }
  if (s & 4) {
    timers++;
    wr8(0x45, 0);
    wr8(0x45, 4);
  }
  outp(0x20, 0x20);
}

static u8 pattern(unsigned i, unsigned k) { return (u8)(i * 7u + k * 13u); }

int main(void) {
  volatile u32 far *tick = (volatile u32 far *)MK_FP(0x40, 0x6C);
  u8 far *buf;
  unsigned seg, i, k, bad = 0, checked = 0;
  u32 phys, t;
  u8 a, b, mask;
  int fail;

#ifdef PM16
  unsigned sel, popf;
  if (pm16_enter()) {
    puts("FAIL  " MODE "  no DPMI host for 16-bit programs: hdpmi16i -r");
    return 5;
  }
  popf = pm16_popf() + pm16_popf();     /* the second time it is a CLI already */
  sel = pm16_dosmem(0x40, &seg);
  if (!sel || (seg & 0xFFFu) + 0x40u > 0x1000u) {
    puts("FAIL  " MODE "  no memory");
    pm16_exit(5);
  }
  buf = (u8 far *)MK_FP(sel, 0);
#else
  if (_dos_allocmem(0x1000, &seg)) {
    puts("FAIL  " MODE "  no 64 KB of memory");
    return 5;
  }
  if ((seg & 0xFFFu) + 0x100u > 0x1000u) /* not across a 64 KB line */
    seg = (seg + 0xFFFu) & 0xF000u;
  buf = (u8 far *)MK_FP(seg, 0);
#endif
  phys = (u32)seg << 4;

  wr8(0x4C, 0);
  delay(2);
  wr8(0x4C, 1);
  delay(2);
  poke8(0x1234, 0xA5);
  poke8(0x1235, 0x5A);
  a = peek8(0x1234);
  b = peek8(0x1235);
  if (a != 0xA5 || b != 0x5A) {
    printf("FAIL  " MODE "  no GUS at 240h: DRAM reads %02X %02X\n", a, b);
    return 5;
  }

  old_isr = GETVECT(VEC);
#ifdef PM16
  pm16_body = isr;
  SETVECT(VEC, 0);
#else
  SETVECT(VEC, isr);
#endif
  mask = (u8)inp(0x21);
  outp(0x21, mask & ~0x20);
  outp(BASE, 8);
  wr8(0x4C, 7);
  for (k = 0; k < UPLOADS; ++k) {
    u16 before = tcs;
    for (i = 0; i < BYTES; ++i)
      buf[i] = pattern(i, k);
    outp(0x0A, 5);
    outp(0x0C, 0);
    outp(0x0B, 0x49);
    outp(2, (u8)phys);
    outp(2, (u8)(phys >> 8));
    outp(0x83, (u8)(phys >> 16));
    outp(3, (u8)(BYTES - 1u));
    outp(3, (u8)((BYTES - 1u) >> 8));
    outp(0x0A, 1);
    wr16(0x42, (u16)((k * (u32)BYTES) >> 4));
    wr8(0x41, 0x21);
    for (t = *tick; tcs == before && *tick - t < 6u;) {
    }
    if (tcs == before)
      break;
  }
  outp(0x0A, 5);
  for (i = 0; i < k; i += 9) {
    unsigned n;
    for (n = 0; n < BYTES; n += 5, ++checked)
      if (peek8((u32)i * BYTES + n) != pattern(n, i))
        ++bad;
  }

  wr8(0x46, 256 - 125);   /* timer 1: 125 x 80 us, so about 100 a second */
  outp(BASE + 8, 4);
  outp(BASE + 9, 1);
  wr8(0x45, 4);
  for (t = *tick; *tick == t;) {
  }
  timers = 0;
  for (t = *tick; *tick - t < 18u;) {
  }
  i = timers;
  wr8(0x45, 0);
  outp(0x21, mask);
  SETVECT(VEC, old_isr);
  wr8(0x4C, 0);
  (void)inp(BASE + 6);

  fail = k != UPLOADS || bad || i < 90u || i > 110u;
#ifdef PM16
  if (popf != 2u) {
    puts("FAIL  " MODE "  interrupts stay off behind a POPF");
    fail = 1;
  }
#endif
  printf("%s  " MODE "  %u of %u uploads, %u of %u bytes wrong, %u timer interrupts in 1 s\n",
         fail ? "FAIL" : "PASS", k, UPLOADS, bad, checked, i);
#ifdef PM16
  pm16_exit(fail ? 5 : 0);
#endif
  return fail ? 5 : 0;
}
