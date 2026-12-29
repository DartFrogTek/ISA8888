/* SPDX-License-Identifier: MIT */
/*
 * cdtest - tries a CD-ROM drive as DOS programs and games use it.
 *
 *   cdtest          the drive letter that MSCDEX or SHSUCDX gave: reads up to
 *                   16 MB of files twice (they must be the same), and if the disc
 *                   has music: the list of tracks, play, pause, go on, the position
 *                   meanwhile, stop
 *   cdtest dev      the driver CD8888 itself, without a drive letter: up to 16 MB
 *                   of sectors twice, and the music
 *   ... quiet       no music
 *
 * One line for each test, PASS, FAIL or SKIP; exit code 0, 5, or 1 without a CD
 * drive.  Real mode.
 */
#include <dos.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
#define TICKS (*(volatile u32 __far *)MK_FP(0x40, 0x6C))
#define MOST (16ul << 20)

static unsigned drive;
static u8 __far *driver;              /* its device header, without a drive letter */
static u8 rq[32], cb[16];

extern void far_call(void (__far * __far *fp)(void), void __far *es_bx);
#pragma aux far_call = "call dword ptr ds:[si]" parm [ds si] [es bx] modify [ax bx cx dx si di];
static void __far *entry_point;

/* A request to the CD driver; returns its status word. */
static u16 request(u8 cmd, u8 len) {
  union REGS r;
  struct SREGS s;
  rq[0] = len;
  rq[1] = 0;
  rq[2] = cmd;
  rq[3] = rq[4] = 0;
  if (driver) {
    entry_point = MK_FP(FP_SEG(driver), *(u16 __far *)(driver + 6));
    far_call((void (__far * __far *)(void))&entry_point, rq);
    entry_point = MK_FP(FP_SEG(driver), *(u16 __far *)(driver + 8));
    far_call((void (__far * __far *)(void))&entry_point, rq);
    return *(u16 *)(rq + 3);
  }
  segread(&s);
  s.es = FP_SEG(rq);
  r.x.ax = 0x1510;
  r.x.cx = drive;
  r.x.bx = FP_OFF(rq);
  int86x(0x2F, &r, &r, &s);
  return *(u16 *)(rq + 3);
}
static u16 bare(u8 cmd) { memset(rq, 0, sizeof rq); return request(cmd, 13); }
static u16 ask(u8 what, u8 len) {
  cb[0] = what;
  memset(rq, 0, sizeof rq);
  *(void __far **)(rq + 14) = cb;
  *(u16 *)(rq + 18) = len;
  return request(3, 26);
}
static u32 sector(const u8 *red) { return ((u32)red[2] * 60u + red[1]) * 75u + red[0] - 150u; }

static u16 play(u32 from, u32 n) {
  memset(rq, 0, sizeof rq);
  *(u32 *)(rq + 14) = from;
  *(u32 *)(rq + 18) = n;
  return request(132, 22);
}
static u32 where(void) {
  u8 red[3];
  if (ask(12, 11) & 0x8000u)
    return 0;
  red[0] = cb[10];
  red[1] = cb[9];
  red[2] = cb[8];
  return sector(red);
}
static void ticks(unsigned n) {
  u32 t = TICKS;
  while (TICKS - t < n) {
  }
}

static u8 b[16384];
static u32 crc, bytes, files;
static void add(unsigned n) {
  unsigned i;
  for (i = 0; i < n; ++i)
    crc = (crc << 5 | crc >> 27) + b[i];
  bytes += n;
}

static int pass_dir(const char *path, int deep) {
  struct find_t ff;
  char p[80];
  unsigned got;
  int h;
  sprintf(p, "%s*.*", path);
  if (_dos_findfirst(p, _A_RDONLY | _A_SUBDIR | _A_HIDDEN | _A_SYSTEM, &ff))
    return deep;
  do {
    if (ff.name[0] == '.' || strlen(path) + strlen(ff.name) > 70u)
      continue;
    sprintf(p, "%s%s", path, ff.name);
    if (ff.attrib & _A_SUBDIR) {
      strcat(p, "\\");
      if (deep < 6 && !pass_dir(p, deep + 1))
        return 0;
      continue;
    }
    if (bytes >= MOST)
      return 1;
    if (_dos_open(p, O_RDONLY, &h))
      return 0;
    ++files;
    do {
      if (_dos_read(h, b, sizeof b, &got)) {
        printf("      %s cannot be read\n", p);
        _dos_close(h);
        return 0;
      }
      add(got);
    } while (got == sizeof b && bytes < MOST);
    _dos_close(h);
  } while (!_dos_findnext(&ff));
  return 1;
}

/* the sectors of the first track, for a driver without a drive letter */
static int pass_sectors(void) {
  u32 end, at;
  u16 n;
  if (ask(10, 7) & 0x8000u)
    return 0;
  end = sector(cb + 3);
  if (cb[2] > 1) {
    cb[1] = 2;
    if (ask(11, 7) & 0x8000u)
      return 0;
    end = sector(cb + 2);
  }
  for (at = 0; at < end && bytes < MOST; at += n) {
    n = end - at > sizeof b / 2048u ? (u16)(sizeof b / 2048u) : (u16)(end - at);
    memset(rq, 0, sizeof rq);
    *(void __far **)(rq + 14) = b;
    *(u16 *)(rq + 18) = n;
    *(u32 *)(rq + 20) = at;
    if (request(128, 27) & 0x8000u || *(u16 *)(rq + 18) != n) {
      printf("      sector %lu cannot be read: status %04X\n", at, *(u16 *)(rq + 3));
      return 0;
    }
    add(n * 2048u);
  }
  files = end;
  return 1;
}

static int read_all(void) {
  char root[4] = "A:\\";
  u32 c, n, t;
  int k, ok, bad;
  root[0] = (char)('A' + drive);
  for (k = 0, c = n = t = 0, ok = 1; k < 2 && ok; ++k) {
    crc = bytes = files = 0;
    t = TICKS;
    ok = (driver ? pass_sectors() : pass_dir(root, 0)) && files;
    t = TICKS - t;
    if (!k) {
      c = crc;
      n = bytes;
    }
  }
  bad = !ok || c != crc || n != bytes;
  printf("%s  CD-ROM drive %-12s%lu %s, %lu KB, %s, %lu KB/s, sum %08lX\n", bad ? "FAIL" : "PASS", driver ? "CD8888" : root, files,
         driver ? "sectors" : "files", bytes / 1024u, !ok ? files ? "NOT all read" : "none found" : bad ? "NOT the same twice" : "the same twice",
         t ? bytes / 1024u * 182u / 10u / t : 0, crc);
  return bad;
}

static int music(void) {
  u32 start, end, a, p, c, d;
  int first, last, k, song = 0, songs = 0, bad;
  if (ask(10, 7) & 0x8000u) {
    puts("FAIL  CD music                 the disc's list of tracks cannot be read");
    return 1;
  }
  first = cb[1];
  last = cb[2];
  end = sector(cb + 3);
  start = 0;
  for (k = first; k <= last; ++k) {
    cb[1] = (u8)k;
    if (ask(11, 7) & 0x8000u) {
      printf("FAIL  CD music                 track %d cannot be looked up\n", k);
      return 1;
    }
    if (song && k == song + 1)
      end = sector(cb + 2);
    if (!(cb[6] & 0x40)) {
      ++songs;
      if (!song) {
        song = k;
        start = sector(cb + 2);
      }
    }
  }
  if (!song) {
    puts("SKIP  CD music                 this disc has none");
    return 0;
  }
  bad = (play(start, end - start) & 0x8000u) != 0;
  ticks(37);
  a = where();
  bad |= !(ask(6, 5) & 0x0200u);      /* busy: it plays */
  bad |= (bare(133) & 0x8000u) != 0;
  ticks(9);
  p = where();
  ticks(18);
  c = where();
  bad |= (ask(15, 11) & 0x8200u) != 0;
  bad |= !(cb[1] & 1);
  bad |= (bare(136) & 0x8000u) != 0;
  ticks(37);
  d = where();
  (void)bare(133);
  (void)bare(133);
  bad |= (ask(6, 5) & 0x0200u) != 0;
  /* two seconds are 150 sectors */
  bad |= a < start + 75u || a > start + 225u || p < a || c > p + 2u || d < c + 75u || d > c + 225u;
  printf("%s  CD music                 %d tracks, track %d: at %lu after 2 s, paused at %lu and %lu, at %lu 2 s later\n",
         bad ? "FAIL" : "PASS", songs, song, a - start, p - start, c - start, d - start);
  return bad;
}

int main(int argc, char **argv) {
  union REGS r;
  int bad, i, quiet = 0, dev = 0;
  for (i = 1; i < argc; ++i) {
    quiet |= !strcmp(argv[i], "quiet");
    dev |= !strcmp(argv[i], "dev");
  }
  if (dev) {
    struct SREGS s;
    int h;
    if (_dos_open("CD8888", O_RDONLY, &h)) {
      puts("SKIP  CD-ROM drive             cd8888 is not loaded");
      return 1;
    }
    cb[0] = 0;
    segread(&s);
    s.ds = FP_SEG(cb);
    r.x.ax = 0x4402;
    r.x.bx = h;
    r.x.cx = 5;
    r.x.dx = FP_OFF(cb);
    int86x(0x21, &r, &r, &s);
    _dos_close(h);
    driver = *(u8 __far **)(cb + 1);
    if (r.x.cflag || !driver) {
      puts("FAIL  CD-ROM drive             the driver does not answer");
      return 5;
    }
  } else {
    memset(&r, 0, sizeof r);
    r.x.ax = 0x1500;
    int86(0x2F, &r, &r);
    if (!r.x.bx) {
      puts("SKIP  CD-ROM drive             no drive letter (cd8888, then shsucdx /D:CD8888)");
      return 1;
    }
    drive = r.x.cx;
  }
  if (ask(6, 5) & 0x8000u || (cb[2] & 8)) {
    puts("FAIL  CD-ROM drive             no disc in it");
    return 5;
  }
  bad = read_all();
  if (!quiet)
    bad |= music();
  return bad ? 5 : 0;
}
