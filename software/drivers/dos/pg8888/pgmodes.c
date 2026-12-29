/* SPDX-License-Identifier: MIT */
/*
 * pgmodes - a test for pg8888: shows a moving picture in each kind of video mode,
 * the way games do it, and watches that the other CPU core does not get in the
 * way: VGA registers must keep what was written to them, and video memory too.
 *
 *   pgmodes           all modes, about three seconds each
 *   pgmodes 13 x      only these: text, 4, 6, d, 12, 13, x, vesa
 *   pgmodes t=1       seconds each
 *   pgmodes hold=2    ... and that long without a change
 *
 * The same source is built for real mode (pgmodes.exe) and for DOS4GW (pgmodes4.exe).
 */
#include <conio.h>
#include <dos.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
#ifdef __386__
#define VP(seg, off) ((volatile u8 *)(((u32)(seg) << 4) + (u32)(off)))
#define VPTR volatile u8 *
#else
#define VP(seg, off) ((volatile u8 __far *)MK_FP((seg), (unsigned)(off)))
#define VPTR volatile u8 __far *
#endif

static u32 ticks(void) {
#ifdef __386__
  return *(volatile u32 *)0x46C;
#else
  u32 a, b;
  do { a = *(volatile u32 __far *)MK_FP(0x40, 0x6C); b = *(volatile u32 __far *)MK_FP(0x40, 0x6C); } while (a != b);
  return a;
#endif
}
static u32 bad_reg, bad_mem, frames;
static unsigned secs = 3, hold;

static void mode(unsigned n) {
  union REGS r;
  memset(&r, 0, sizeof r);
#ifdef __386__
  r.x.eax = n;
  int386(0x10, &r, &r);
#else
  r.x.ax = n;
  int86(0x10, &r, &r);
#endif
}
static void retrace(void) {
  u32 t = ticks();
  while ((inp(0x3DA) & 8) && ticks() - t < 3) {}
  while (!(inp(0x3DA) & 8) && ticks() - t < 3) {}
}
static void colors(unsigned shift) {
  unsigned i;
  outp(0x3C8, 0);
  for (i = 0; i < 256; i++) {
    outp(0x3C9, (i + shift) & 63);
    outp(0x3C9, i >> 2);
    outp(0x3C9, 63 - ((i >> 1) & 63));
  }
}
/* the index is mine, and so is what I wrote: as long as nobody else is there */
static void registers(void) {
  unsigned i;
  u8 v;
  for (i = 0; i < 40; i++) {
    outp(0x3CE, 8);
    outp(0x3CF, i * 5 & 255);
    v = (u8)inp(0x3CF);
    if (v != (i * 5 & 255) || inp(0x3CE) != 8) bad_reg++;
    outp(0x3C4, 2);
    outp(0x3C5, i & 15);
    v = (u8)inp(0x3C5);
    if (v != (i & 15) || inp(0x3C4) != 2) bad_reg++;
    outp(0x3D4, 0x0F);
    v = (u8)inp(0x3D4);
    if (v != 0x0F) bad_reg++;
  }
  outpw(0x3CE, 0xFF08);
  outpw(0x3C4, 0x0F02);
}

static void text(void) {
  VPTR p = VP(0xB800, 0);
  static const char *say = "The PicoGFX shows this too. ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789 ";
  u32 t0;
  unsigned i, k = 0;
  mode(3);
  for (i = 0; i < 2000; i++) { p[i * 2] = say[i % 66]; p[i * 2 + 1] = (u8)(i / 80 < 8 ? 7 : (i / 80 * 7) & 127); }
  for (i = 0; i < 256; i++) { p[(20 * 80 + i % 80 + i / 80 * 80) * 2] = (u8)i; p[(20 * 80 + i % 80 + i / 80 * 80) * 2 + 1] = 0x1F; }
  for (t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++) {
    p[k % 80 * 2 + 1] = 0x4E;
    retrace();
    p[k % 80 * 2 + 1] = 7;
  }
}
static void cga(unsigned m) {
  VPTR p = VP(0xB800, 0);
  u32 t0;
  unsigned y, x, k;
  mode(m);
  for (k = 0, t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++) {
    for (y = 0; y < 200; y++)
      for (x = 0; x < 80; x++)
        p[(y & 1) * 8192u + (y >> 1) * 80 + x] = (u8)(m == 4 ? ((x >> 2) + (y >> 4) + k) % 4 * 0x55 : (x + (y >> 3) + k) & 8 ? 0xFF : (y & 7) == 7 ? 0x55 : 0);
    retrace();
  }
}
/* 16 colors: a background drawn once, tiles copied from hidden memory by the
   card's latches (write mode 1), and a start address that moves */
static void ega(unsigned m) {
  VPTR p = VP(0xA000, 0);
  const unsigned w = m == 0xD ? 40 : 80, h = m == 0xD ? 200 : 480, hide = m == 0xD ? 24000 : 40000;
  unsigned y, x, k, i;
  u32 t0;
  mode(m);
  outpw(0x3CE, 0x0205);                 /* write mode 2: a color for 8 pixels */
  for (y = 0; y < h; y++) for (x = 0; x < w; x++) { outp(0x3CE, 8); outp(0x3CF, 255); (void)p[y * w + x]; p[y * w + x] = (u8)((x / 5 + y / 25) & 15); }
  for (y = 0; y < 16; y++) for (x = 0; x < 2; x++) { (void)p[hide + y * 2 + x]; p[hide + y * 2 + x] = (u8)((y / 4 + x * 5) & 15); }
  outpw(0x3CE, 0x0005);
  for (k = 0, t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++) {
    const unsigned at = (k * 3 % (h - 20)) * w + k % (w - 4);
    registers();
    outpw(0x3CE, 0x0105);
    for (y = 0; y < 16; y++) for (x = 0; x < 2; x++) p[at + y * w + x] = p[hide + y * 2 + x];
    outpw(0x3CE, 0x0005);
    for (i = 0; i < 4; i++) {           /* did all four planes arrive? */
      outp(0x3CE, 4); outp(0x3CF, i);
      for (y = 0; y < 16; y++) for (x = 0; x < 2; x++)
        if (p[at + y * w + x] != (((y / 4 + x * 5) >> i & 1) ? 255 : 0)) bad_mem++;
    }
    if (m == 0xD) { outpw(0x3D4, (k & 31) * 40 / 8 << 8 | 0x0D); }
    retrace();
  }
}
static void ball(u8 *b, unsigned k) { /* a part of a frame in memory: 64 rows */
  unsigned x, y;
  for (y = 0; y < 64; y++) for (x = 0; x < 320; x++) b[y * 320u + x] = (u8)((x * x / 64 + y * y / 8 + k * 3) & 255);
}
static u8 buf[64 * 320u];
static void mcga(void) {
  VPTR p = VP(0xA000, 0);
  unsigned k, y, x;
  u32 t0;
  mode(0x13);
  colors(0);
  for (y = 0; y < 200; y++) for (x = 0; x < 320; x++) p[y * 320u + x] = (u8)(x ^ y);
  for (k = 0, t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++) {
    ball(buf, k);
    for (x = 0; x < sizeof buf; x++) p[(40 * 320u) + x] = buf[x];
    if (k % 16 == 15) colors(k / 16);
    retrace();
  }
}
/* as Doom does it: 320x200 in four planes, three pages, shown one after the other */
static void modex(void) {
  static const unsigned pages[3] = { 0, 0x4000, 0x8000u };
  unsigned k, y, x, pl;
  u32 t0;
  mode(0x13);
  outp(0x3C4, 4); outp(0x3C5, (inp(0x3C5) & ~8) | 4);
  outp(0x3CE, 5); outp(0x3CF, inp(0x3CF) & ~0x13);
  outp(0x3CE, 6); outp(0x3CF, inp(0x3CF) & ~2);
  outpw(0x3C4, 0x0F02);
  { VPTR p = VP(0xA000, 0); for (y = 0; y < 65535u; y++) p[y] = 0; }
  outp(0x3D4, 0x14); outp(0x3D5, inp(0x3D5) & ~0x40);
  outp(0x3D4, 0x17); outp(0x3D5, inp(0x3D5) | 0x40);
  colors(0);
  for (k = 0, t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++) {
    VPTR p = VP(0xA000, pages[k % 3]);
    registers();
    outp(0x3C4, 2);                     /* once, and then only the value, as Doom */
    for (pl = 0; pl < 4; pl++) {
      outp(0x3C5, 1 << pl);
      for (y = 0; y < 200; y += 2) for (x = pl; x < 320; x += 4) {
        const u8 v = (u8)((x + y + k * 4) & 255);
        p[y * 80 + x / 4] = v;
        p[y * 80 + 80 + x / 4] = v;
      }
    }
    outp(0x3CE, 4);
    for (pl = 0; pl < 4; pl++) {
      outp(0x3CF, pl);
      for (y = 0; y < 200; y += 10) for (x = pl; x < 320; x += 4) if (p[y * 80 + x / 4] != (u8)((x + y + k * 4) & 255)) bad_mem++;
    }
    outp(0x3D4, 0x0C); outp(0x3D5, pages[k % 3] >> 8);
    retrace();
  }
}
/* 640x480 in 256 colors, by the 64 KB window */
static void bank(unsigned n) {
  union REGS r;
  memset(&r, 0, sizeof r);
#ifdef __386__
  r.x.eax = 0x4F05; r.x.edx = n;
  int386(0x10, &r, &r);
#else
  r.x.ax = 0x4F05; r.x.dx = n;
  int86(0x10, &r, &r);
#endif
}
static int vesa(void) {
  VPTR p = VP(0xA000, 0);
  union REGS r;
  u32 t0, at;
  unsigned k, b, x;
  memset(&r, 0, sizeof r);
#ifdef __386__
  r.x.eax = 0x4F02; r.x.ebx = 0x101;
  int386(0x10, &r, &r);
#else
  r.x.ax = 0x4F02; r.x.bx = 0x101;
  int86(0x10, &r, &r);
#endif
  if (r.w.ax != 0x4F) return 0;
  colors(0);
  for (k = 0, t0 = ticks(); ticks() - t0 < secs * 18; frames++, k++)
    for (b = 0, at = 0; b < 5; b++) {
      bank(b);
      for (x = 0; at < 307200ul; at++) {
        p[x] = (u8)((at % 640 / 4 + at / 640 / 2 + k * 8) & 255);
        if (++x == 0) { at++; break; }
#ifdef __386__
        if (x == 65536) { at++; break; }
#endif
      }
    }
  return 1;
}

static int want(int argc, char **argv, const char *n) {
  int i, any = 0;
  for (i = 1; i < argc; i++) {
    if (strchr(argv[i], '=')) continue;
    any = 1;
    if (!stricmp(argv[i], n)) return 1;
  }
  return !any;
}

int main(int argc, char **argv) {
  static const char *const n[] = { "text", "4", "6", "d", "12", "13", "x", "vesa" };
  static u32 f[8], br[8], bm[8];
  int i, rc = 0;
  for (i = 1; i < argc; i++)
    if (argv[i][0] == 't' && argv[i][1] == '=') secs = (unsigned)atoi(argv[i] + 2);
    else if (!strnicmp(argv[i], "hold=", 5)) hold = (unsigned)atoi(argv[i] + 5);
  for (i = 0; i < 8; i++) {
    if (!want(argc, argv, n[i])) continue;
    frames = bad_reg = bad_mem = 0;
    switch (i) {
    case 0: text(); break;
    case 1: cga(4); break;
    case 2: cga(6); break;
    case 3: ega(0xD); break;
    case 4: ega(0x12); break;
    case 5: mcga(); break;
    case 6: modex(); break;
    case 7: if (!vesa()) frames = 0; break;
    }
    { u32 t = ticks(); while (ticks() - t < hold * 18) {} }
    f[i] = frames ? frames : 1; br[i] = bad_reg; bm[i] = bad_mem;
  }
  mode(3);
  for (i = 0; i < 8; i++)
    if (f[i]) {
      printf("mode %-4s %5lu pictures drawn, %lu wrong registers, %lu wrong bytes\n", n[i], f[i], br[i], bm[i]);
      if (br[i] || bm[i]) rc = 1;
    }
  printf("pgmodes: %s\n", rc ? "FAIL" : "PASS");
  return rc;
}
