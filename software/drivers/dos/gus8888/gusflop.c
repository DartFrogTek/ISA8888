/* SPDX-License-Identifier: MIT */
/*
 * gusflop - a program that plays on a GUS while it reads a floppy: the files on
 * A: are read twice, once in silence and once while a timer of the card starts
 * a DMA upload about 60 times a second from its interrupt handler, as a game's
 * sound code does.  The files must be the same both times, every upload must
 * end, and what is in the card's memory must be right.  Every eighth upload is
 * read back at once, which on gus8888 must wait for its end.  One line at the end,
 * PASS or FAIL; exit code 0 or 5.
 *
 * `gusflop net` (real mode only) also pings the router about ten times a second
 * from the same handler, with 1000 checked bytes, through a packet driver
 * (ne8888).
 *
 * `gusflop E:` also uses the hard disk E: (hd8888) in the same way: 1 MB of the files
 * in its main directory, and a file of 256 KB that is written, read back and
 * deleted.  kb=256 makes that a quarter.
 *
 * It needs gus8888 and fd8888, a disk with some files in A:, where it only
 * reads.  gusflop.exe is a real-mode program (gus8888 with JEMMEX and QPIEMU), gusflop4.exe
 * the same for DOS4GW, as most games are.  Build with -s, because the interrupt
 * handler runs on other stacks; for real mode also with -zu (the same reason)
 * and -2: with -3 the handler would change the upper halves of registers that it
 * does not save.
 * Card at 240h, IRQ 5, DMA 1.
 */
#include <conio.h>
#include <dos.h>
#include <fcntl.h>
#include <i86.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

#ifdef __386__
#define FAR
#define LOW(a) ((volatile u32 *)(a))
#define MODE "protected-mode"
#else
#define FAR __far
#define LOW(a) ((volatile u32 FAR *)MK_FP(0, a))
#define MODE "real-mode"
#endif

#ifndef __386__
#include "../it8dos/pktping.h"
static int ping_due;
#endif
static int net, hard;                 /* hard: the hard disk's letter */
static u32 hard_kb = 1024;

#define BASE  0x240
#define VEC   13         /* IRQ 5 */
#define SLOTS 64u        /* uploads go round in the card's first 64 KB */
#define BYTES 1024u
#define TICKS LOW(0x46C)

static void wr8(u8 reg, u8 v) { outp(BASE + 0x103, reg); outp(BASE + 0x105, v); }
static void wr16(u8 reg, u16 v) { outp(BASE + 0x103, reg); outpw(BASE + 0x104, v); }
static u8 rd8(u8 reg) { outp(BASE + 0x103, reg); return (u8)inp(BASE + 0x105); }
static u8 peek8(u32 a) { wr16(0x43, (u16)a); wr8(0x44, (u8)(a >> 16)); return (u8)inp(BASE + 0x107); }

static u8 pattern(u32 i, u32 k) { return (u8)(i * 7u + k * 13u + (i >> 8)); }

static u8 FAR *buf;
static u32 phys;
static volatile u32 ups, tcs, timers, late, early_bad;
static volatile int playing, on_way;
static u32 in_slot[SLOTS];            /* 1 + the number of the upload that is there */

static void upload(void) {
  u32 k = ups;
  unsigned i;
  if (on_way) {                       /* the last one is not over yet: a real program skips a beat */
    late++;
    return;
  }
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
  in_slot[k % SLOTS] = k + 1u;
  on_way = 1;
  ups++;
  wr16(0x42, (u16)((k % SLOTS * BYTES) >> 4));
  wr8(0x41, 0x21);
  if ((k & 7u) == 7u && peek8(k % SLOTS * BYTES) != pattern(0, k))
    early_bad++;                      /* read at once: the driver must finish the upload first */
}

static void (__interrupt __far *old_isr)();
static void __interrupt __far isr(void) {
  u8 s = (u8)inp(BASE + 6);
  if (s & 0x80) {
    (void)rd8(0x41);
    tcs++;
    on_way = 0;
  }
  if (s & 4) {
    timers++;
    wr8(0x45, 0);
    wr8(0x45, 4);
#ifndef __386__
    if (timers % 6u == 0)
      ping_due = net;
    if (playing && ping_due && pk_ping())
      ping_due = 0;                   /* else again at the next one */
#endif
    if (playing)
      upload();
  }
  outp(0x20, 0x20);
}

static u32 crc32(u32 c, const u8 *b, unsigned n) {
  unsigned j;
  for (; n; --n)
    for (c ^= *b++, j = 0; j < 8u; ++j)
      c = (c >> 1) ^ (0xEDB88320ul & (0ul - (c & 1u)));
  return c;
}

/* A file is written to the hard disk, and read back: 0 = failed. */
static int write_one(u8 *b, unsigned size, u32 *crc) {
  char name[20];
  unsigned i, k;
  int h, ok = 1;
  u32 c = 0, d = 0;
  sprintf(name, "%c:\\GUSFLOP.TMP", hard);
  if ((h = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0600)) < 0)
    return 0;
  for (k = 0; k < (unsigned)(hard_kb / 16u) && ok; ++k) {
    for (i = 0; i < size; ++i)
      b[i] = pattern(i, k * 3u + 1u);
    c = crc32(c, b, size);
    ok = write(h, b, size) == (int)size;
  }
  if (close(h))
    ok = 0;
  if (ok && (h = open(name, O_RDONLY | O_BINARY)) >= 0) {
    for (k = 0; k < (unsigned)(hard_kb / 16u) && ok; ++k) {
      ok = read(h, b, size) == (int)size;
      d = crc32(d, b, size);
    }
    close(h);
  } else
    ok = 0;
  remove(name);
  *crc ^= c ^ d;                      /* 0 if they are the same */
  return ok;
}

/* One pass over the files of a drive: CRC-32 of all, the bytes in *n.  0 = failed. */
static int pass_drive(int drive, u32 most, u32 *crc, u32 *n) {
  static u8 b[4096];
  struct find_t ff;
  char name[20];
  unsigned rc;
  int h, got;
  u32 had = *n;
  sprintf(name, "%c:\\*.*", drive);
  for (rc = _dos_findfirst(name, _A_RDONLY | _A_ARCH, &ff); rc == 0 && *n - had < most; rc = _dos_findnext(&ff)) {
    sprintf(name, "%c:\\%s", drive, ff.name);
    if ((h = open(name, O_RDONLY | O_BINARY)) < 0)
      return 0;
    while (*n - had < most) {
      if ((got = read(h, b, sizeof b)) < 0) {
        close(h);
        return 0;
      }
      if (!got)
        break;
      *crc = crc32(*crc, b, (unsigned)got);
      *n += (u32)got;
    }
    close(h);
  }
  if (*n == had)
    return 0;
  return drive == 'A' || write_one(b, sizeof b, crc);
}
static int pass(u32 *crc, u32 *n) {
  *crc = 0xFFFFFFFFul;
  *n = 0;
  return pass_drive('A', 0xFFFFFFFFul, crc, n) && (!hard || pass_drive(hard, hard_kb * 1024u, crc, n));
}

static int dma_memory(void) {
#ifdef __386__
  union REGS r;
  memset(&r, 0, sizeof r);
  r.w.ax = 0x100;
  r.w.bx = 0x100;
  int386(0x31, &r, &r);
  if (r.x.cflag)
    return 0;
  phys = (u32)r.w.ax << 4;
#else
  unsigned seg;
  if (_dos_allocmem(0x100, &seg) != 0)
    return 0;
  phys = (u32)seg << 4;
#endif
  if ((phys & 0xFFFFul) + BYTES > 0x10000ul) /* not across a 64 KB line */
    phys = (phys + 0xFFFFul) & 0xFFFF0000ul;
#ifdef __386__
  buf = (u8 *)phys;
#else
  buf = (u8 FAR *)MK_FP((u16)(phys >> 4), 0);
#endif
  return 1;
}

/* The network card gives its address back. */
static int done(int rc) {
#ifndef __386__
  if (net)
    pk_end();
#endif
  return rc;
}

#ifdef __386__
/* A disk error is a failed call here.  DOS would ask "Retry, Ignore, Fail?", and with the
   output in a file nobody sees the question.  Real-mode code answers it: DOS/4GW crashes in a
   handler that is set with _harderr() (2026-12-29). */
static int no_questions(void) {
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
#else
static int FAR on_error(unsigned dev, unsigned code, unsigned FAR *hdr) {
  (void)dev;
  (void)code;
  (void)hdr;
  return _HARDERR_FAIL;
}
static int no_questions(void) {
  _harderr(on_error);
  return 1;
}
#endif

int main(int argc, char **argv) {
  u32 crc1 = 0, crc2 = 0, n1 = 0, n2 = 0, t, ticks, bad = 0, checked = 0, k;
  unsigned i;
  u8 mask;
  int ok1, ok2, fail;

  (void)no_questions();
  for (ok1 = 1; ok1 < argc; ++ok1)
    if (!strcmp(argv[ok1], "net"))
      net = 1;
    else if (argv[ok1][0] && argv[ok1][1] == ':')
      hard = argv[ok1][0] & 0xDF;
    else if (!strncmp(argv[ok1], "kb=", 3))
      hard_kb = (u32)atol(argv[ok1] + 3);
#ifndef __386__
  if (net) {
    const char *why = pk_open();
    if (!why && (why = pk_start()) != 0)
      pk_close();
    if (why) {
      printf("FAIL  GUS, floppy and network %s\n", why);
      return 5;
    }
    pk.bytes = 1000;
  }
#endif
  if (!dma_memory()) {
    puts("FAIL  GUS and floppy          not enough memory");
    return done(5);
  }
  ok1 = pass(&crc1, &n1);
  if (!ok1) {
    puts(hard ? "FAIL  GUS, floppy, hard disk  no files that can be read on A: and the hard disk, or it cannot be written"
              : "FAIL  GUS and floppy          no files that can be read on A:");
    return done(5);
  }

  wr8(0x4C, 0);
  delay(2);
  wr8(0x4C, 1);
  delay(2);
  old_isr = _dos_getvect(VEC);
  _dos_setvect(VEC, isr);
  mask = (u8)inp(0x21);
  outp(0x21, mask & ~0x20);
  outp(BASE, 8);
  wr8(0x4C, 7);
  wr8(0x46, 256 - 200);               /* timer 1: 200 x 80 us */
  outp(BASE + 8, 4);
  outp(BASE + 9, 1);
  wr8(0x45, 4);

  playing = 1;
  t = *TICKS;
  ok2 = pass(&crc2, &n2);
  ticks = *TICKS - t;
  playing = 0;
  for (t = *TICKS; on_way && *TICKS - t < 18u;) {
  }
  _disable();
  wr8(0x45, 0);
  _enable();
  outp(0x21, mask);
  _dos_setvect(VEC, old_isr);

  for (i = 0; i < SLOTS; ++i)
    if (in_slot[i])
      for (k = i & 3u; k < BYTES; k += 5u, ++checked)
        if (peek8((u32)i * BYTES + k) != pattern(k, in_slot[i] - 1u))
          ++bad;
  wr8(0x4C, 0);
  (void)inp(BASE + 6);

  fail = !ok2 || crc1 != crc2 || n1 != n2 || tcs != ups || bad || early_bad || ups < 20u;
  printf("%s  %s GUS and floppy%s  %lu KB %s in %lu s, %lu of %lu uploads ended, %lu not started in time, "
         "%lu of %lu bytes wrong, %lu too early\n",
         fail ? "FAIL" : "PASS", MODE, hard ? " and hard disk" : "", n2 / 1024u,
         !ok2 ? "NOT read" : crc1 == crc2 && n1 == n2 ? "read" : "read WRONG", ticks * 10u / 182u, tcs, ups, late, bad,
         checked, early_bad);
#ifndef __386__
  if (net) {
    int bad_net = pk.bad || !pk.sent || pk.replies + 1u + pk.sent / 50u < pk.sent;
    printf("%s  network meanwhile         %u of %u pings of 1000 bytes came back, %u wrong, %u not sent at once\n",
           bad_net ? "FAIL" : "PASS", pk.replies, pk.sent, pk.bad, pk.refused);
    fail |= bad_net;
  }
#endif
  return done(fail ? 5 : 0);
}
