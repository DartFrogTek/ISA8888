/* SPDX-License-Identifier: MIT */
/*
 * hdtest - writes files to a drive, reads them back and compares, for hd8888.
 *
 *   hdtest e: [kb=2048] [keep]
 *
 * Many small files and one big one in a new directory HDTEST.TMP, in pieces of
 * different sizes, and then all of it again after DOS has forgotten it.  The
 * files go away at the end, unless "keep" is given.  Any DOS drive will do.
 * Build: wcl -ml -2 -bt=dos hdtest.c
 */
#include <direct.h>
#include <dos.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PIECE 32256u
#define SMALL 40u
typedef unsigned long u32;

static char dir[20];
static unsigned char *buf;
static unsigned long wrong;

static u32 ticks(void) { return *(volatile u32 __far *)MK_FP(0x40, 0x6C); }
static u32 kb_s(u32 bytes, u32 t) { return t ? bytes / 1024u * 182u / 10u / t : 0; }
static void fill(unsigned file, u32 at, unsigned n) {
  unsigned i;
  for (i = 0; i < n; ++i, ++at)
    buf[i] = (unsigned char)(at * 7u + (at >> 9) * 31u + (at >> 16) + file * 13u);
}
static void name_of(char *to, unsigned k) { sprintf(to, "%s\\F%u.DAT", dir, k); }

static int put(unsigned k, u32 size, u32 *t) {
  char n[40];
  u32 at = 0, t0;
  unsigned part = 0, m, got;
  int h, bad;
  name_of(n, k);
  if (_dos_creat(n, _A_NORMAL, &h))
    return 0;
  while (at < size) {
    m = k ? 100u + (part++ * 977u) % 5000u : PIECE;
    if (m > size - at)
      m = (unsigned)(size - at);
    fill(k, at, m);
    t0 = ticks();
    bad = _dos_write(h, buf, m, &got) != 0 || got != m;
    *t += ticks() - t0;
    if (bad) {
      _dos_close(h);
      return 0;
    }
    at += m;
  }
  t0 = ticks();
  bad = _dos_close(h) != 0;
  *t += ticks() - t0;
  return !bad;
}

static int check(unsigned k, u32 size, u32 *t) {
  static unsigned char want[256];
  char n[40];
  u32 at = 0, t0;
  unsigned part = 0, m, got, i, j;
  int h, bad = 0;
  name_of(n, k);
  if (_dos_open(n, 0, &h))
    return 0;
  while (at < size && !bad) {
    m = k ? 1u + (part++ * 1231u) % 7000u : PIECE;
    if (m > size - at)
      m = (unsigned)(size - at);
    t0 = ticks();
    bad = _dos_read(h, buf, m, &got) != 0 || got != m;
    *t += ticks() - t0;
    for (i = 0; i < m && !bad; i += j) {
      for (j = 0; j < sizeof want && i + j < m; ++j)
        want[j] = (unsigned char)((at + i + j) * 7u + ((at + i + j) >> 9) * 31u + ((at + i + j) >> 16) + k * 13u);
      if (memcmp(want, buf + i, j)) {
        printf("%s: wrong bytes at %lu\n", n, at + i);
        ++wrong;
        bad = 1;
      }
    }
    at += m;
  }
  _dos_close(h);
  return !bad;
}

static u32 small_size(unsigned k) { return (u32)k * k * 37u + 1u; }

/* A disk error is a failed call here.  DOS would ask "Retry, Ignore, Fail?", and with the
   output in a file nobody sees the question. */
static int __far on_error(unsigned dev, unsigned code, unsigned __far *hdr) {
  (void)dev;
  (void)code;
  (void)hdr;
  return _HARDERR_FAIL;
}

int main(int argc, char **argv) {
  u32 big = 2048, tw = 0, tr = 0, ts = 0, sum = 0, before, after;
  struct diskfree_t f;
  unsigned drive, k;
  int keep = 0, i, ok = 1, turn;
  char n[40];
  _harderr(on_error);
  if (argc < 2 || argv[1][1] != ':' || argv[1][2]) {
    puts("hdtest <drive:> [kb=2048] [keep]   writes files, reads them back and compares");
    return 1;
  }
  for (i = 2; i < argc; ++i)
    if (!strncmp(argv[i], "kb=", 3)) big = strtoul(argv[i] + 3, NULL, 10);
    else if (!strcmp(argv[i], "keep")) keep = 1;
  big *= 1024u;
  drive = (argv[1][0] & 0xDFu) - 'A' + 1u;
  if (_dos_getdiskfree(drive, &f)) {
    printf("%s is not there\n", argv[1]);
    return 1;
  }
  before = (u32)f.avail_clusters * f.sectors_per_cluster / 2u;
  if (before < big / 1024u + 3000u) {
    puts("Not enough room for the test.");
    return 1;
  }
  buf = malloc(PIECE);
  sprintf(dir, "%s\\HDTEST.TMP", argv[1]);
  if (!buf || mkdir(dir)) {
    printf("%s cannot be made (is it there from a test that was broken off?)\n", dir);
    return 1;
  }
  for (k = 1; k <= SMALL && ok; ++k, sum += small_size(k - 1))
    ok = put(k, small_size(k), &ts);
  if (ok)
    ok = put(0, big, &tw);
  if (!ok)
    puts("Writing failed.");
  for (turn = 0; turn < 2 && ok; ++turn) {
    tr = 0;
    bdos(0x0D, 0, 0);
    ok = check(0, big, &tr);
    for (k = SMALL; k && ok; --k)
      ok = check(k, small_size(k), &ts);
    if (!ok && !wrong)
      puts("Reading failed.");
  }
  if (!keep) {
    for (k = 0; k <= SMALL; ++k) {
      name_of(n, k);
      unlink(n);
    }
    rmdir(dir);
    _dos_getdiskfree(drive, &f);
    after = (u32)f.avail_clusters * f.sectors_per_cluster / 2u;
    if (ok && after != before) {
      printf("%lu KB free afterwards, not %lu\n", after, before);
      ok = 0;
    }
  }
  if (ok)
    printf("PASS  disk %s                 %u small files and one of %lu KB written, read twice and compared; %lu KB/s written, %lu KB/s read\n",
           argv[1], SMALL, big / 1024u, kb_s(big, tw), kb_s(big, tr));
  else
    printf("FAIL  disk %s                 see above\n", argv[1]);
  return ok ? 0 : 2;
}
