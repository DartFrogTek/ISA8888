/* SPDX-License-Identifier: MIT */
/*
 * sbtest - plays a tone on a Sound Blaster in each way that games use, and
 * counts the card's interrupts: one sound after the other (14h), without a gap
 * (1Ch), high speed (90h, before DSP 4), and on a Sound Blaster 16 8 and 16 bits
 * the newer way (C6h, B6h).  Each is about 1.5 seconds.  Half of the buffer is
 * written anew at each interrupt, as a game does.
 *
 *   sbtest         the tones
 *   sbtest flop    then reads the files on A: twice, in silence and while a tone
 *                  plays: they must be the same, and the tone must go on afterwards
 *   sbtest E:      then writes, reads and compares a file on that drive (hd8888) while a
 *                  tone plays: the tone must not stop for it.  The file goes away again
 *   sbtest E: F:   the same on both drives (hd8888 and id8888), a piece on each in turns
 *   sbtest gus     then with a GUS next to it (gus8888 /both): its timer, and an upload
 *                  eight times a second from its interrupt, while each tone plays
 *   sbtest net     (real mode) pings the router meanwhile, through a packet driver
 *
 * One line for each test, PASS or FAIL; exit code 0, 5, or 1 if no Sound Blaster
 * answers.  IRQ and DMA channel come from BLASTER, else 5 and 1.  With H5 there the
 * 16-bit tone goes over DMA 5, as games do it, and the floppy test plays that too.
 * sbtest.exe is a real-mode program, sbtest4.exe the same for DOS4GW, sbtest2.exe
 * (-dPM16, small model, with pm16.asm) the tones from 16-bit protected mode.
 * Build as gusflop.c.
 */
#include <conio.h>
#include <dos.h>
#include <fcntl.h>
#include <i86.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

#ifdef __386__
#define FAR
#define LOW(a) ((volatile u32 *)(a))
#define MODE "protected mode"
#elif defined(PM16)
#include "pm16.h"
#define FAR __far
#define LOW(a) ((volatile u32 FAR *)MK_FP(0x40, (a) - 0x400))
#define MODE "16-bit protected mode"
#define exit_with(c) (pm16_exit((u8)(c)), (c))
#else
#define HAS_NET
#define FAR __far
#define LOW(a) ((volatile u32 FAR *)MK_FP(0, a))
#define MODE "real mode"
#endif

#ifdef HAS_NET
#include "../it8dos/pktping.h"
static int net;
static volatile int ping_on;
static u32 ping_at;
#endif

#ifndef PM16
#define exit_with(c) (c)
#define GETVECT _dos_getvect
#define SETVECT(v, p) _dos_setvect(v, (void (__interrupt __far *)())(p))
#else
#define GETVECT pm16_getvect
#define SETVECT(v, p) pm16_setvect(v, (void __far *)(p))
#endif

#define BASE  0x220
#define HALF  512u
#define TICKS LOW(0x46C)

/* A line is on the disk before the next test: after a crash the report shows how far it came. */
#ifdef PM16
#define said() ((void)0)
#else
#define said() ((void)fsync(1))
#endif

static unsigned irq = 5, dma = 1, dma16, major, minor;
static u8 FAR *buf;
static u32 phys;
static volatile u32 irqs, others;
static volatile int one_by_one, bits16;
static u16 phase;
static u8 half;

static void dsp(u8 v)
{
  u16 n = 0;
  while ((inp(BASE + 0xC) & 0x80) && --n) {
  }
  outp(BASE + 0xC, v);
}
static int dsp_in(void)
{
  u16 n = 0;
  while (!(inp(BASE + 0xE) & 0x80))
    if (!--n)
      return -1;
  return inp(BASE + 0xA);
}
static int reset(void)
{
  outp(BASE + 6, 1);
  delay(1);
  outp(BASE + 6, 0);
  delay(1);
  return dsp_in() == 0xAA;
}

/* A soft triangle, about 340 Hz at 11 kHz. */
static void fill(unsigned at, unsigned n)
{
  unsigned i;
  for (i = 0; i < n; ++i, phase += 2000u) {
    u16 p = phase < 0x8000u ? phase : (u16)~phase;
    if (!bits16) {
      buf[at + i] = (u8)(0x40u + (p >> 8));
    } else {
      int v = (int)(p - 0x4000u) / 2;
      buf[at + i] = (u8)v;
      buf[at + ++i] = (u8)((unsigned)v >> 8);
    }
  }
}

static void set_dma(unsigned ch, u32 at, unsigned n, u8 mode);
static void set_dma16(unsigned ch, u32 at, unsigned n, u8 mode);
static void channel(unsigned n, int again)
{
  if (bits16 && dma16)
    set_dma16(dma16, phys, n, again ? 0x58 : 0x48);
  else
    set_dma(dma, phys, n, again ? 0x58 : 0x48);
}

static void one(void)
{
  fill(0, HALF);
  channel(HALF, 0);
  dsp(0x14);
  dsp((u8)(HALF - 1u));
  dsp((u8)((HALF - 1u) >> 8));
}

static void __far *old_isr;
#ifdef PM16
static void isr(void)
#else
static void __interrupt __far isr(void)
#endif
{
  int mine = 1;
  if (major >= 4u) {                  /* as games do: is it this card's? */
    outp(BASE + 4, 0x82);
    mine = inp(BASE + 5) & (bits16 ? 2 : 1);
  }
  if (!mine) {
    others++;
  } else {
    (void)inp(BASE + (bits16 ? 0xF : 0xE));
    irqs++;
    if (one_by_one == 1) {
      one();
    } else if (!one_by_one) {
      fill(half ? HALF : 0, HALF);
      half ^= 1u;
    }
#ifdef HAS_NET
    if (ping_on && *TICKS - ping_at >= 2u && pk_ping())
      ping_at = *TICKS;
#endif
  }
  if (irq >= 8u)
    outp(0xA0, 0x20);
  outp(0x20, 0x20);
}

/* ---- a GUS at 240h, as ULTRASND says ---- */

#define GUS    0x240
#define SLOTS  32u                    /* uploads go round in the card's first 32 KB */
#define BYTES  1024u
static int gus;
static unsigned g_irq = 5, g_dma = 1;
static u8 FAR *g_buf;
static u32 g_phys, in_slot[SLOTS];    /* 1 + the number of the upload that is there */
static volatile u32 g_ups, g_ends, g_timers, g_late;
static volatile int g_on, on_way;

static void g8(u8 reg, u8 v) { outp(GUS + 0x103, reg); outp(GUS + 0x105, v); }
static void g16(u8 reg, u16 v) { outp(GUS + 0x103, reg); outpw(GUS + 0x104, v); }
static u8 g_peek(u32 a) { g16(0x43, (u16)a); g8(0x44, (u8)(a >> 16)); return (u8)inp(GUS + 0x107); }
static u8 pattern(u32 i, u32 k) { return (u8)(i * 7u + k * 13u + (i >> 8)); }

static void set_dma(unsigned ch, u32 at, unsigned n, u8 mode)
{
  static const u8 page[4] = { 0x87, 0x83, 0x81, 0x82 };
  outp(0x0A, 4 | ch);
  outp(0x0C, 0);
  outp(0x0B, mode | ch);
  outp(ch * 2u, (u8)at);
  outp(ch * 2u, (u8)(at >> 8));
  outp(page[ch], (u8)(at >> 16));
  outp(ch * 2u + 1u, (u8)(n - 1u));
  outp(ch * 2u + 1u, (u8)((n - 1u) >> 8));
  outp(0x0A, ch);
}
/* The second DMA chip counts words and takes the address without its lowest bit. */
static void set_dma16(unsigned ch, u32 at, unsigned n, u8 mode)
{
  unsigned c = ch - 4u, port = 0xC0u + 4u * c, w = (unsigned)(at >> 1) & 0xFFFFu;
  outp(0xD4, 4 | c);
  outp(0xD8, 0);
  outp(0xD6, mode | c);
  outp(port, (u8)w);
  outp(port, (u8)(w >> 8));
  outp(ch == 5u ? 0x8B : ch == 6u ? 0x89 : 0x8A, (u8)(at >> 16) & 0xFE);
  outp(port + 2u, (u8)(n / 2u - 1u));
  outp(port + 2u, (u8)((n / 2u - 1u) >> 8));
  outp(0xD4, c);
}
static void g_upload(void)
{
  u32 k = g_ups;
  unsigned i;
  if (on_way) {
    g_late++;
    return;
  }
  for (i = 0; i < BYTES; ++i)
    g_buf[i] = pattern(i, k);
  set_dma(g_dma, g_phys, BYTES, 0x48);
  in_slot[k % SLOTS] = k + 1u;
  on_way = 1;
  g_ups++;
  g16(0x42, (u16)((k % SLOTS * BYTES) >> 4));
  g8(0x41, 0x21);
}
static void (__interrupt __far *g_old)();
static void __interrupt __far g_isr(void)
{
  u8 s = (u8)inp(GUS + 6);
  if (s & 0x80) {
    outp(GUS + 0x103, 0x41);
    (void)inp(GUS + 0x105);
    g_ends++;
    on_way = 0;
  }
  if (s & 4) {
    g_timers++;
    g8(0x45, 0);
    g8(0x45, 4);
    if (g_on && (g_timers & 7u) == 0)
      g_upload();
  }
  if (g_irq >= 8u)
    outp(0xA0, 0x20);
  outp(0x20, 0x20);
}
static unsigned vec_of(unsigned q) { return q < 8u ? 8u + q : 0x68u + q; }
static void open_irq(unsigned q)
{
  if (q < 8u) {
    outp(0x21, inp(0x21) & ~(1u << q));
  } else {
    outp(0xA1, inp(0xA1) & ~(1u << (q - 8u)));
    outp(0x21, inp(0x21) & ~4u);
  }
}
static void gus_start(void)
{
  g8(0x4C, 0);
  delay(2);
  g8(0x4C, 1);
  delay(2);
  g_old = _dos_getvect(vec_of(g_irq));
  _dos_setvect(vec_of(g_irq), g_isr);
  open_irq(g_irq);
  outp(GUS, 8);
  g8(0x4C, 7);
  g8(0x46, 256 - 200);                /* timer 1: 200 x 80 us */
  outp(GUS + 8, 4);
  outp(GUS + 9, 1);
  g8(0x45, 4);
  g_on = 1;
}
static int gus_end(u32 ticks)
{
  u32 t, want = ticks * 549254ul / 160000ul, bad = 0, checked = 0;
  unsigned i, k;
  int fail;
  g_on = 0;
  for (t = *TICKS; on_way && *TICKS - t < 18u;) {
  }
  _disable();
  g8(0x45, 0);
  _enable();
  _dos_setvect(vec_of(g_irq), g_old);
  for (i = 0; i < SLOTS; ++i)
    if (in_slot[i])
      for (k = i & 3u; k < BYTES; k += 5u, ++checked)
        if (g_peek((u32)i * BYTES + k) != pattern(k, in_slot[i] - 1u))
          ++bad;
  g8(0x4C, 0);
  (void)inp(GUS + 6);
  fail = bad || !g_ups || g_ends != g_ups || g_timers < want / 2u;
  printf("%s  %s GUS meanwhile            %lu of %lu uploads ended, %lu not started in time, %lu of %lu bytes wrong, %lu timer interrupts, %lu expected\n",
         fail ? "FAIL" : "PASS", MODE, g_ends, g_ups, g_late, bad, checked, g_timers, want);
  return fail ? 5 : 0;
}

static u8 mask0, mask1;
static void hook(void)
{
  mask0 = (u8)inp(0x21);
  mask1 = (u8)inp(0xA1);
  old_isr = GETVECT(vec_of(irq));
#ifdef PM16
  pm16_body = isr;
  SETVECT(vec_of(irq), 0);
#else
  SETVECT(vec_of(irq), isr);
#endif
  open_irq(irq);
}
static void unhook(void)
{
  outp(0x21, mask0);
  outp(0xA1, mask1);
  SETVECT(vec_of(irq), old_isr);
}

static void start(int how)
{
  half = 0;
  irqs = others = 0;
  phase = 0;
  bits16 = how == 5;
  one_by_one = how == 1;
  if (how >= 4) {
    dsp(0x41);
    dsp(0x56);
    dsp(0x22);                        /* 22050 */
  } else {
    dsp(0xD1);
    dsp(0x40);
    dsp(how == 3 ? 0xD3 : 0xA6);      /* 22222 or 11111 */
  }
  if (how == 1) {
    one();
    return;
  }
  fill(0, 2u * HALF);
  channel(2u * HALF, 1);
  if (how <= 3) {
    dsp(0x48);
    dsp((u8)(HALF - 1u));
    dsp((u8)((HALF - 1u) >> 8));
    dsp(how == 3 ? 0x90 : 0x1C);
  } else {
    unsigned n = (how == 5 ? HALF / 2u : HALF) - 1u;
    dsp(how == 5 ? 0xB6 : 0xC6);
    dsp(how == 5 ? 0x10 : 0x00);
    dsp((u8)n);
    dsp((u8)(n >> 8));
  }
}
static u32 rate(int how) { return how == 3 ? 22222ul : how == 4 ? 22050ul : how == 5 ? 44100ul : 11111ul; }

/* The end: no new sound, and what waits is acknowledged. */
static void stop(void)
{
  one_by_one = 2;
  (void)reset();
  outp(0x0A, 4 | dma);
  if (dma16)
    outp(0xD4, 4 | (dma16 - 4u));
}

static int tone(int how, const char *name)
{
  u32 t, want, ticks = 27;
  int bad;
  if (!reset())
    return 5;
  for (t = *TICKS; *TICKS == t;) {
  }
  t = *TICKS;
  start(how);
  while (*TICKS - t < ticks) {
  }
  want = irqs;
  stop();
  t = want;
  want = ticks * 549254ul / 10000ul * rate(how) / 1000ul / HALF;
  bad = t + 3u + want / 12u < want || t > want + 2u || others;
  printf("%s  %s %-28s %lu interrupts, %lu expected%s\n", bad ? "FAIL" : "PASS", MODE, name, t, want, others ? ", some not the card's" : "");
  said();
  return bad ? 5 : 0;
}

static int pass(u32 *crc, u32 *n)
{
  static u8 b[4096];
  struct find_t ff;
  char name[20];
  unsigned i, j, rc;
  int h, got;
  u32 c = 0xFFFFFFFFul;
  *n = 0;
  for (rc = _dos_findfirst("A:\\*.*", _A_RDONLY | _A_ARCH, &ff); rc == 0; rc = _dos_findnext(&ff)) {
    sprintf(name, "A:\\%s", ff.name);
    if ((h = open(name, O_RDONLY | O_BINARY)) < 0)
      return 0;
    for (;;) {
      if ((got = read(h, b, sizeof b)) < 0) {
        close(h);
        return 0;
      }
      if (!got)
        break;
      for (i = 0; i < (unsigned)got; ++i)
        for (c ^= b[i], j = 0; j < 8u; ++j)
          c = (c >> 1) ^ (0xEDB88320ul & (0ul - (c & 1u)));
      *n += (u32)got;
    }
    close(h);
  }
  *crc = c;
  return *n != 0;
}

static int flop(void)
{
  u32 c1 = 0, c2 = 0, n1 = 0, n2 = 0, t, during, after, want;
  int ok, how, rc = 0;
  if (!pass(&c1, &n1)) {
    puts("FAIL  Sound Blaster and floppy    no files that can be read on A:");
    return 5;
  }
  for (how = 1; how <= 5; how += how == 2 ? 3 : 1) {
    int bad;
    if (how == 5 && !dma16)
      break;
    (void)reset();
    start(how);
    t = *TICKS;
    ok = pass(&c2, &n2);
    t = *TICKS - t;
    during = irqs;
    delay(400);                       /* the disk is quiet: the sound is back */
    after = irqs;
    delay(1000);
    after = irqs - after;
    stop();
    want = rate(how) / HALF;
    bad = !ok || c1 != c2 || n1 != n2 || after + 3u < want || after > want + 2u;
    printf("%s  %s Sound Blaster and floppy, %s: %lu KB %s in %lu s, %lu interrupts meanwhile, then %lu in a second, %lu expected\n",
           bad ? "FAIL" : "PASS", MODE, how == 1 ? "14h" : how == 2 ? "1Ch" : "16 bits on DMA 5", n2 / 1024u,
           !ok ? "NOT read" : c1 == c2 && n1 == n2 ? "read" : "read WRONG", t * 10u / 182u, during, after, want);
    said();
    rc |= bad ? 5 : 0;
  }
  return rc;
}

/* A disk without DMA (hd8888): it and the sound go on side by side. */
static int disk(char letter, char other)
{
  static u8 b[4096];
  char name[] = "X:\\SBTEST.TMP", name2[] = "X:\\SBTEST.TMP", what[24];
  u32 t, done, want, n;
  unsigned i, k, turn = 0;
  int how, rc = 0, h, bad, hs[2], two = other != 0, w;
  name[0] = letter;
  name2[0] = other;
  sprintf(what, two ? "disks %c: and %c:" : "disk %c:", letter, other);
  if (two)
    unlink(name2);
  unlink(name);                       /* one that a crash left behind cannot be opened */
  for (how = 1; how <= 5; how += how == 2 ? 3 : 1) {
    const char *why = "";
    if (how == 5 && !dma16)
      break;
    (void)reset();
    start(how);
    n = 0;
    t = *TICKS;
    do {
      ++turn;
      for (w = 0; w <= two; ++w)
        if ((hs[w] = open(w ? name2 : name, O_RDWR | O_BINARY | O_CREAT | O_TRUNC, S_IREAD | S_IWRITE)) < 0) {
          why = ", NO file can be made there";
          if (w)
            close(hs[0]);
          break;
        }
      if (*why)
        break;
      for (k = 0; k < 16u; ++k) {
        for (i = 0; i < sizeof b; ++i)
          b[i] = (u8)(i * 7u + (i >> 8) * 31u + k * 13u + turn);
        for (w = 0; w <= two; ++w)
          if (write(hs[w], b, sizeof b) != (int)sizeof b)
            why = ", NOT written";
      }
      for (w = 0; w <= two; ++w)
        (void)lseek(hs[w], 0, SEEK_SET);
      for (k = 0; k < (two ? 32u : 16u) && !*why; ++k) {
        unsigned part = two ? k / 2u : k;
        h = hs[two ? k & 1u : 0];
        memset(b, 0, sizeof b);
        if (read(h, b, sizeof b) != (int)sizeof b)
          why = ", NOT read";
        for (i = 0; i < sizeof b && !*why; ++i)
          if (b[i] != (u8)(i * 7u + (i >> 8) * 31u + part * 13u + turn))
            why = ", read WRONG";
      }
      for (w = 0; w <= two; ++w)
        close(hs[w]);
      n += two ? 128u : 64u;
    } while (!*why && *TICKS - t < 73ul);
    done = *TICKS - t;
    want = irqs;
    stop();
    t = want;
    want = done * 549254ul / 10000ul * rate(how) / 1000ul / HALF;
    bad = *why || t + 3u + want / 12u < want || t > want + 2u + want / 100u;
    printf("%s  %s Sound Blaster and %s, %s: %lu KB written and compared in %lu s%s, %lu interrupts meanwhile, %lu expected\n",
           bad ? "FAIL" : "PASS", MODE, what, how == 1 ? "14h" : how == 2 ? "1Ch" : "16 bits on DMA 5", n, done * 10u / 182u, why, t, want);
    said();
    rc |= bad ? 5 : 0;
  }
  unlink(name);
  if (two)
    unlink(name2);
  return rc;
}

static int dma_memory(void)
{
#ifdef __386__
  union REGS r;
  memset(&r, 0, sizeof r);
  r.w.ax = 0x100;
  r.w.bx = 0x100;
  int386(0x31, &r, &r);
  if (r.x.cflag)
    return 0;
  phys = (u32)r.w.ax << 4;
#elif defined(PM16)
  unsigned seg, sel = pm16_dosmem(0x40, &seg);
  if (!sel || ((u32)(seg & 0xFFFu) << 4) + 2u * HALF > 0x10000ul)
    return 0;
  phys = (u32)seg << 4;
  buf = (u8 FAR *)MK_FP(sel, 0);
  return 1;
#else
  unsigned seg;
  if (_dos_allocmem(0x100, &seg) != 0)
    return 0;
  phys = (u32)seg << 4;
#endif
#ifndef PM16
  if ((phys & 0xFFFFul) + 2u * HALF + BYTES > 0x10000ul)
    phys = (phys + 0xFFFFul) & 0xFFFF0000ul;
#ifdef __386__
  buf = (u8 *)phys;
#else
  buf = (u8 FAR *)MK_FP((u16)(phys >> 4), 0);
#endif
  g_buf = buf + 2u * HALF;
  g_phys = phys + 2u * HALF;
  return 1;
#endif
}

#ifdef __386__
/* A disk error is a failed call here.  DOS would ask "Retry, Ignore, Fail?", and with the
   output in a file nobody sees the question.  Real-mode code answers it: DOS/4GW crashes in a
   handler that is set with _harderr() (2026-12-29). */
static int no_questions(void)
{
  union REGS r;
  u8 *p;
  memset(&r, 0, sizeof r);
  r.w.ax = 0x100;                     /* 16 bytes below 1 MB */
  r.w.bx = 1;
  int386(0x31, &r, &r);
  if (r.x.cflag)
    return 0;
  p = (u8 *)((u32)r.w.ax << 4);
  p[0] = 0xB0;                        /* mov al,3; iret */
  p[1] = 3;
  p[2] = 0xCF;
  r.w.cx = r.w.ax;
  r.w.dx = 0;
  r.w.ax = 0x201;                     /* the real-mode vector; DOS puts its own back at the end */
  r.h.bl = 0x24;
  int386(0x31, &r, &r);
  return !r.x.cflag;
}
#elif !defined(PM16)
static int FAR on_error(unsigned dev, unsigned code, unsigned FAR *hdr)
{
  (void)dev;
  (void)code;
  (void)hdr;
  return _HARDERR_FAIL;
}
static int no_questions(void)
{
  _harderr(on_error);
  return 1;
}
#endif

int main(int argc, char **argv)
{
  const char *b = getenv("BLASTER");
  const char *u = getenv("ULTRASND");
  u32 t;
  int rc = 0, floppy = 0, i;
  char letter = 0, other = 0;
  setbuf(stdout, NULL);
#ifndef PM16
  (void)no_questions();
#endif
  for (; b && *b; ++b) {
    if (*b == 'I')
      irq = atoi(b + 1);
    if (*b == 'D')
      dma = atoi(b + 1);
    if (*b == 'H')
      dma16 = atoi(b + 1);
  }
  for (i = 1; i < argc; ++i) {
    floppy |= !strcmp(argv[i], "flop");
    gus |= !strcmp(argv[i], "gus");
    if (argv[i][0] && argv[i][1] == ':' && !argv[i][2])
      *(letter ? &other : &letter) = (char)(argv[i][0] & 0xDF);
#ifdef HAS_NET
    net |= !strcmp(argv[i], "net");
#endif
  }
#ifdef PM16
  gus = floppy = letter = other = 0;          /* one handler only, and no files */
  if (pm16_enter()) {
    puts("FAIL  no DPMI host for 16-bit programs: hdpmi16i -r");
    return 5;
  }
#endif
  if (!dma_memory()) {
    puts("FAIL  not enough memory");
    return exit_with(5);
  }
  if (!reset()) {
    puts("FAIL  no Sound Blaster at 220h");
    return exit_with(1);
  }
  dsp(0xE1);
  major = dsp_in();
  if (dma16 < 5u || dma16 > 7u || major < 4u)
    dma16 = 0;
  minor = dsp_in();
  printf("Sound Blaster at 220h, DSP %u.%02u, IRQ %u, DMA %u", major, minor, irq, dma);
  printf(dma16 ? " and %u\n" : "\n", dma16);
#ifdef HAS_NET
  if (net) {
    const char *why = pk_open();
    if (!why && (why = pk_start()) != 0)
      pk_close();
    if (why) {
      printf("FAIL  network %s\n", why);
      return exit_with(5);
    }
    pk.bytes = 1000;
    ping_on = 1;
  }
#endif
  if (gus) {                          /* 240,play DMA,record DMA,IRQ,MIDI IRQ */
    unsigned a, b1, c;
    if (!u || sscanf(u, "%x,%u,%u,%u", &a, &b1, &c, &g_irq) != 4 || a != GUS) {
      puts("FAIL  GUS meanwhile             SET ULTRASND=240,1,1,3,3 is missing");
      return exit_with(5);
    }
    g_dma = b1;
    if (inp(GUS + 6) == 0xFF) {
      puts("FAIL  GUS meanwhile             no GUS at 240h: gus8888 /both");
      return exit_with(5);
    }
  }
  hook();
  if (gus)
    gus_start();
  t = *TICKS;
  rc |= tone(1, "one after the other (14h)");
  if (major >= 2u)
    rc |= tone(2, "without a gap (1Ch)");
  if (major == 3u || (major == 2u && minor))
    rc |= tone(3, "high speed (90h)");
  if (major >= 4u) {
    rc |= tone(4, "SB16, 8 bits (C6h)");
    rc |= tone(5, dma16 ? "SB16, 16 bits on DMA 5 (B6h)" : "SB16, 16 bits (B6h)");
  }
  if (floppy)
    rc |= flop();
  if (letter)
    rc |= disk(letter, other);
  if (gus)
    rc |= gus_end(*TICKS - t);
#ifdef HAS_NET
  ping_on = 0;
  if (net)
    delay(100);
#endif
  unhook();
#ifdef HAS_NET
  if (net) {
    int bad = pk.bad || !pk.sent || pk.replies + 1u + pk.sent / 50u < pk.sent;
    printf("%s  network meanwhile         %u of %u pings of 1000 bytes came back, %u wrong, %u not sent at once\n",
           bad ? "FAIL" : "PASS", pk.replies, pk.sent, pk.bad, pk.refused);
    pk_end();
    rc |= bad ? 5 : 0;
  }
#endif
  return exit_with(rc);
}
