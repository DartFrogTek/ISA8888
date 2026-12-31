/* SPDX-License-Identifier: MIT */
/*
 * regplan - the plan of regall.bat (`regress all`): which tests fit the cards of this PC, which
 * one is next after a restart, and the report of all of them.
 *
 *   regplan new [nonet] [quick] [noscsi]   a new run; the stick's AUTOEXEC.BAT goes on with it
 *   regplan plan        after the search: CARDS.BAT (it8dos cards list=) says what is there
 *   regplan next        REGSTEP.BAT names the next part.  Exit code 1 = all done, 2 = the PC must be
 *                       off for 30 seconds first, 3 = Esc was pressed
 *   regplan after       a part has ended: the same exit codes, 0 = restart the PC
 *   regplan end         the report is complete, AUTOEXEC.BAT is as before
 *
 * Every part has the PC to itself, because gus8888 and JEMMEX stay until a restart.  Its state is
 * written to REGALL.ON before it begins, so a part that stops the PC is counted as failed, and the next
 * start goes on behind it.  The parts write reports of their own; this one looks for lines
 * that begin with FAIL, RESULT: or WAIT in them, and puts all of them into REGALL.TXT.
 * Build: wcl -ml -2 -bt=dos regplan.c
 */
#include <conio.h>
#include <ctype.h>
#include <dos.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STATE "REGALL.ON"
#define DETAIL "REGALL.DET"
#define REPORT "REGALL.TXT"
#define CARDS "CARDS.BAT"
#define HOOK "if exist C:\\REGALL.ON C:\\REGALL.BAT go"
#define MAX_PARTS 24

/* P, F, S = passed, failed, left out; - = to do; ? = to do if a SCSI card is found;
   r = running; w = again after a power-off */
typedef struct part {
  char state;
  char name[12], arg[12], mode[8], file[14];
  char title[56], note[64];
} part;
static part p[MAX_PARTS];
static int n;
static char opts[40];

static int has(const char *word) { return strstr(opts, word) != NULL; }

static void strip(char *s) {
  size_t k = strlen(s);
  while (k && (s[k - 1] == '\n' || s[k - 1] == '\r' || s[k - 1] == ' '))
    s[--k] = 0;
}

static char *field(char **s) {
  char *a = *s, *e = strchr(a, '|');
  if (e)
    *e++ = 0;
  else
    e = a + strlen(a);
  *s = e;
  return a;
}
static void set(char *to, size_t size, const char *from) {
  strncpy(to, from, size - 1);
  to[size - 1] = 0;
}

static int load(void) {
  char l[220], *s;
  FILE *f = fopen(STATE, "r");
  if (!f)
    return 0;
  if (fgets(l, sizeof l, f)) {
    strip(l);
    set(opts, sizeof opts, l);
  }
  while (n < MAX_PARTS && fgets(l, sizeof l, f)) {
    strip(l);
    if (!l[0] || l[1] != '|')
      continue;
    s = l;
    p[n].state = field(&s)[0];
    set(p[n].name, sizeof p[n].name, field(&s));
    set(p[n].arg, sizeof p[n].arg, field(&s));
    set(p[n].mode, sizeof p[n].mode, field(&s));
    set(p[n].file, sizeof p[n].file, field(&s));
    set(p[n].title, sizeof p[n].title, field(&s));
    set(p[n].note, sizeof p[n].note, field(&s));
    ++n;
  }
  fclose(f);
  return 1;
}

static void copy_into(FILE *to, const char *from) {
  static char b[2048];
  size_t k;
  FILE *f = fopen(from, "rb");
  if (!f)
    return;
  while ((k = fread(b, 1, sizeof b, f)) > 0)
    fwrite(b, 1, k, to);
  fclose(f);
}

/* The state, and the report as it is now: whatever stops the PC, both are on the stick. */
static void save(void) {
  int i, failed = 0, left = 0;
  FILE *f = fopen(STATE, "w");
  if (f) {
    fprintf(f, "%s\n", opts);
    for (i = 0; i < n; ++i)
      fprintf(f, "%c|%s|%s|%s|%s|%s|%s\n", p[i].state, p[i].name, p[i].arg, p[i].mode, p[i].file, p[i].title, p[i].note);
    fclose(f);
  }
  f = fopen(REPORT, "wb");
  if (f) {
    fputs("ISA8888 extended regression on DOS (regress all)\r\n\r\n", f);
    for (i = 0; i < n; ++i) {
      char c = p[i].state;
      failed += c == 'F';
      left += c == '-' || c == '?' || c == 'r' || c == 'w';
      fprintf(f, "%s  %2d. %-52s%s%s\r\n", c == 'P' ? "PASS" : c == 'F' ? "FAIL" : c == 'S' ? "SKIP" : c == 'r' ? "runs" : "    ", i + 1, p[i].title,
              p[i].note[0] ? " " : "", p[i].note);
    }
    if (n)
      fprintf(f, "\r\nRESULT: %s\r\n", left ? "not finished yet" : failed ? "FAIL" : "PASS");
    copy_into(f, DETAIL);
    fclose(f);
  }
  bdos(0x0D, 0, 0);
}

/* ---- the stick's AUTOEXEC.BAT ---- */

/* its name: FreeDOS can have another one, SHELL=... /P:\FDAUTO.BAT */
static const char *auto_name(void) {
  static char name[40];
  static const char *const cfg[2] = { "C:\\FDCONFIG.SYS", "C:\\CONFIG.SYS" };
  char l[160], *s;
  int i, k;
  FILE *f = NULL;
  strcpy(name, "C:\\AUTOEXEC.BAT");
  for (i = 0; i < 2 && !f; ++i)
    f = fopen(cfg[i], "r");
  if (!f)
    return name;
  while (fgets(l, sizeof l, f)) {
    strupr(l);
    if (strstr(l, "SHELL") && ((s = strstr(l, "/P:")) != NULL || (s = strstr(l, "/P=")) != NULL)) {
      s += 3;
      if (isalpha(s[0]) && s[1] == ':')
        s += 2;
      while (*s == '\\')
        ++s;
      for (k = 3; k < (int)sizeof name - 1 && *s > ' '; ++k)
        name[k] = *s++;
      if (k > 3)
        name[k] = 0;
      else
        strcpy(name, "C:\\AUTOEXEC.BAT");
    }
  }
  fclose(f);
  return name;
}

/* on = 1: its last line goes on with the run; 0: that line is out again.  0 = failed. */
static int hook(int on) {
  static const char tmp[] = "C:\\REGALL.TMP";
  const char *name = auto_name();
  char l[300];
  unsigned attr = 0;
  size_t k;
  int ok, end = 1;
  FILE *f, *t = fopen(tmp, "wb");
  if (!t)
    return 0;
  f = fopen(name, "rb");
  while (f && fgets(l, sizeof l, f)) {
    char *z = strchr(l, 26);
    if (z)
      *z = 0;
    if (strstr(l, "REGALL.ON"))
      continue;
    fputs(l, t);
    k = strlen(l);
    if (k)
      end = l[k - 1] == '\n';
    if (z)
      break;
  }
  if (f)
    fclose(f);
  if (on)
    fprintf(t, "%s%s\r\n", end ? "" : "\r\n", HOOK);
  ok = !ferror(t);
  if (fclose(t) || !ok) {
    remove(tmp);
    return 0;
  }
  if (_dos_getfileattr(name, &attr) == 0 && attr & _A_RDONLY)
    _dos_setfileattr(name, attr & ~_A_RDONLY);
  remove(name);
  return rename(tmp, name) == 0;
}

/* ---- the plan ---- */

/* CARDS.BAT has "set NAME=value" lines; the last one counts */
static const char *card(const char *name) {
  static char v[4][16];
  static int turn;
  char l[80], *r;
  size_t k = strlen(name);
  FILE *f = fopen(CARDS, "r");
  r = v[turn++ & 3];
  r[0] = 0;
  while (f && fgets(l, sizeof l, f)) {
    strip(l);
    if (!strnicmp(l, "set ", 4) && !strnicmp(l + 4, name, k) && l[4 + k] == '=')
      set(r, 16, l + 5 + k);
  }
  if (f)
    fclose(f);
  return r;
}
static int there(const char *file) { return access(file, 0) == 0; }

static void add(char state, const char *name, const char *arg, const char *mode, const char *file, const char *title, const char *note) {
  part *q;
  if (n == MAX_PARTS)
    return;
  q = &p[n++];
  q->state = state;
  set(q->name, sizeof q->name, name);
  set(q->arg, sizeof q->arg, arg);
  set(q->mode, sizeof q->mode, mode);
  set(q->file, sizeof q->file, file);
  set(q->title, sizeof q->title, title);
  set(q->note, sizeof q->note, note);
}

static void plan(void) {
  int gus, ide, sb, full = !has("quick"), scsi = !has("noscsi");
  char pg[16];
  const char *back;
  set(pg, sizeof pg, card("PGUS"));
  gus = *card("GUS") || pg[0];
  ide = *card("IDE") != 0;
  sb = atoi(card("SB"));
  n = 0;
  back = pg[0] ? "gus" : "";
  /* a second Sound Blaster at 220h, a second AdLib at 388h */
#define TWICE "the Sound Blaster has its ports"
  add('-', "main", has("nonet") ? "nonet" : "", back, "REGRESS.TXT", "every card alone, all at once, the games", "");
  if (ide) {
    if (gus)
      add('-', "ide", "gus", back, "REGIDE.TXT", "PC started from the IDE disk, GUS sound", "");
    if (sb)
      add('-', "ide", "sb", back, "REGIDE.TXT", "PC started from the IDE disk, Sound Blaster sound", "");
    if (!gus && !sb)
      add('-', "ide", "none", back, "REGIDE.TXT", "PC started from the IDE disk", "");
  } else
    add('S', "ide", "", "", "", "PC started from the IDE disk", "no disk on an IDE port");
  if (full && gus && there("C:\\DOOM\\DOOM.EXE"))
    add('-', "ram", "", back, "REGRAM.TXT", "Doom from memory (doomgus ram)", "");
  if (full && pg[0]) {
    add((char)(sb ? 'S' : '-'), "mode", "adlib", "", "PGMODE.TXT", "PicoGUS as an AdLib", sb ? TWICE : "");
    add((char)(sb ? 'S' : '-'), "mode", "psg", "", "PGMODE.TXT", "PicoGUS as Tandy sound and Game Blaster", sb ? TWICE : "");
    add('-', "mode", "midi", "", "PGMODE.TXT", "PicoGUS as a MIDI port", "");
    add((char)(sb ? 'S' : '-'), "mode", "sb", "", "PGMODE.TXT", "PicoGUS as a Sound Blaster, and its CD-ROM drive", sb ? TWICE : "");
  }
  if (full && sb && gus)     /* without a GUS "main" was on it already */
    add('-', "mode", sb == 4 && !*card("SBPNP") ? "sb16" : "sbcard", back, "PGMODE.TXT", "Sound Blaster with the GUS next to it", "");
  if (full && sb && pg[0])
    add('-', "mode", "both", "", "PGMODE.TXT", "Sound Blaster and GUS in one game", "");
  if (!scsi)
    add('S', "scsi", "", "", "", "SCSI disk", "noscsi");
  else {
    /* next to a GUS hd8888 puts the card at 320h: no MIDI in these parts */
    add(*card("SCSI") ? '-' : 'S', "scsi", has("nonet") ? "nonet" : "", back, "REGRESS.TXT",
        gus ? "SCSI disk with everything else, GUS sound" : "SCSI disk with everything else, Sound Blaster sound",
        *card("SCSI") ? "" : "no SCSI card with a disk");
    add('?', "scsiboot", gus ? "gus" : sb ? "sb" : "none", back, "REGIDE.TXT", "PC started from the SCSI disk", "");
    back = !pg[0] ? "" : sb ? "midi" : "sb";        /* this part plays on a Sound Blaster */
    if (ide)
      add('?', "two", "", back, "REGTWO.TXT", "SCSI and IDE disk at the same time", "");
  }
  if (pg[0] && strcmp(pg, "?"))
    add('-', "back", "", pg, "REGBACK.TXT", "PicoGUS back in the mode it had", "");
}

/* ---- one part after the other ---- */

static void stamp(FILE *f) {
  time_t t = time(NULL);
  struct tm *m = localtime(&t);
  fprintf(f, "%04d-%02d-%02d %02d:%02d", m->tm_year + 1900, m->tm_mon + 1, m->tm_mday, m->tm_hour, m->tm_min);
}

/* The part that runs has ended, or stopped the PC.  1 = the PC must be off before the next one. */
static int finish(void) {
  int i, bad = 0, ended = 0, wait = 0, off = 0, left_out = 0, second;
  char l[260];
  FILE *f, *d;
  for (i = 0; i < n && p[i].state != 'r'; ++i) {
  }
  if (i == n)
    return 0;
  second = !strcmp(p[i].note, "second try");
  p[i].note[0] = 0;
  if ((f = fopen(p[i].file, "r")) != NULL) {
    while (fgets(l, sizeof l, f)) {
      strip(l);
      if (!strncmp(l, "FAIL", 4) || !strncmp(l, "RESULT: FAIL", 12) || !strncmp(l, "RESULT: not", 11)) {
        if (!bad++ && !strncmp(l, "FAIL  ", 6)) {
          set(p[i].note, 44, l + 6);
          strip(p[i].note);
        }
      }
      ended |= !strncmp(l, "RESULT:", 7);
      left_out |= !strncmp(l, "RESULT: SKIP", 12);
      wait |= !strncmp(l, "WAIT", 4);
      off |= strstr(l, "ower off at the wall") != NULL || strstr(l, "ff at the wall for 30") != NULL;
    }
    fclose(f);
  }
  if (wait && second) {
    wait = 0;
    bad = ended = 1;
    strcpy(p[i].note, "the same after a power-off, see below");
  }
  for (f = NULL; *p[i].note && (f == NULL); f = stdout) {   /* '|' parts the fields of REGALL.ON */
    char *s;
    for (s = p[i].note; *s; ++s)
      if (*s == '|')
        *s = '/';
  }
  p[i].state = wait ? 'w' : bad || !ended ? 'F' : left_out ? 'S' : 'P';
  if (!wait && !ended && !bad)
    strcpy(p[i].note, "did not finish");
  if ((d = fopen(DETAIL, "ab")) != NULL) {
    fprintf(d, "\r\n======== %d. %s: %s, ", i + 1, p[i].title, wait ? "waits for a power-off" : p[i].state == 'P' ? "PASS" : p[i].state == 'S' ? "left out" : ended ? "FAIL" : "FAIL, did not finish");
    stamp(d);
    fputs("\r\n", d);
    copy_into(d, p[i].file);
    fclose(d);
  }
  printf("\nPart %d of %d, %s: %s\n", i + 1, n, p[i].title, wait ? "needs a power-off first" : p[i].state == 'P' ? "PASS" : p[i].state == 'S' ? "left out" : "FAIL");
  return wait || (off && bad);
}

/* The next part to do, or n.  Parts that need a SCSI card are left out when none was found. */
static int pick(void) {
  int i;
  for (i = 0; i < n; ++i)
    if (p[i].state == 'w')
      return i;
  for (i = 0; i < n; ++i) {
    if (p[i].state == '?' && !*card("SCSI")) {
      p[i].state = 'S';
      strcpy(p[i].note, "no SCSI card with a disk");
    }
    if (p[i].state == '-' || p[i].state == '?')
      return i;
  }
  return n;
}

/* 1 = Esc */
static int countdown(const char *what, int seconds) {
  volatile unsigned long __far *tick = (volatile unsigned long __far *)MK_FP(0x40, 0x6C);
  unsigned long t0 = *tick;
  int left = seconds + 1, now;
  while (kbhit())
    getch();
  for (;;) {
    now = seconds - (int)((*tick - t0) * 10ul / 182ul);
    if (now <= 0 || *tick < t0)
      break;
    if (now != left)
      printf("\r%s in %2d s. Esc stops here.  ", what, left = now);
    fflush(stdout);
    if (kbhit()) {
      int c = getch();
      if (c == 27) {
        puts("\n\nStopped. The next start of the PC asks again; regall go goes on, regall stop ends the run.");
        return 1;
      }
      if (c == 13)
        break;
    }
  }
  puts("");
  return 0;
}

int main(int argc, char **argv) {
  int i, off;
  FILE *f;
  const char *what = argc > 1 ? argv[1] : "";
  if (!strcmp(what, "new")) {
    opts[0] = 0;
    strcpy(opts, "run");
    for (i = 2; i < argc; ++i)
      if (!strcmp(argv[i], "nonet") || !strcmp(argv[i], "quick") || !strcmp(argv[i], "noscsi")) {
        if (!has(argv[i])) {
          strcat(opts, " ");
          strcat(opts, argv[i]);
        }
      } else {
        printf("regress all: %s is not nonet, quick or noscsi\n", argv[i]);
        return 1;
      }
    remove("REGALL.OLD");
    rename(REPORT, "REGALL.OLD");
    remove(CARDS);
    if ((f = fopen(DETAIL, "wb")) == NULL) {
      puts("The stick cannot be written.");
      return 1;
    }
    fputs("\r\nStarted ", f);
    stamp(f);
    fprintf(f, ", options:%s\r\n", opts[3] ? opts + 3 : " none");
    fclose(f);
    if ((f = fopen("REGSTEP.BAT", "w")) != NULL) {
      fprintf(f, "set SU=%s\n", has("noscsi") ? "" : "disks");
      fclose(f);
    }
    if (!hook(1)) {
      printf("%s cannot be changed.\n", auto_name());
      return 1;
    }
    save();
    return 0;
  }
  if (!load()) {
    puts("No regress all is running.");
    return 1;
  }
  if (!strcmp(what, "plan")) {
    plan();
    save();
    puts("\nThe plan for these cards:");
    for (i = 0; i < n; ++i)
      printf("%s %2d. %s%s%s\n", p[i].state == 'S' ? " no" : "   ", i + 1, p[i].title, p[i].note[0] ? ": " : p[i].state == '?' ? ", if there is one" : "",
             p[i].note);
    return 0;
  }
  if (!strcmp(what, "next") || !strcmp(what, "after")) {
    off = finish();
    i = pick();
    save();
    if (i == n)
      return 1;
    if (off) {
      puts("\nSwitch the PC off at the wall for 30 seconds, then start it from the stick again:\nthe test goes on by itself.");
      return 2;
    }
    if (what[0] == 'a')
      return countdown("The PC restarts", 10) ? 3 : 0;
    printf("\nPart %d of %d: %s\n", i + 1, n, p[i].title);
    if (countdown("It begins", 8))
      return 3;
    if ((f = fopen("REGSTEP.BAT", "w")) == NULL)
      return 1;
    fprintf(f, "set STEP=%s\nset ARG=%s\nset PMODE=%s\nset REP=%s\nset SU=%s\nset NONET=%s\n", p[i].name, p[i].arg, p[i].mode, p[i].file,
            has("noscsi") ? "" : "disks", has("nonet") ? "nonet" : "");
    fclose(f);
    if (p[i].file[0]) {
      char old[14];
      set(old, sizeof old, p[i].file);
      strcpy(strchr(old, '.'), ".OLD");
      remove(old);
      rename(p[i].file, old);
    }
    if (p[i].state == 'w')                /* only once more */
      set(p[i].note, sizeof p[i].note, "second try");
    p[i].state = 'r';
    save();
    return 0;
  }
  if (!strcmp(what, "end")) {
    save();
    puts("");
    for (i = 0; i < n; ++i)
      printf("%s  %2d. %s%s%s\n", p[i].state == 'P' ? "PASS" : p[i].state == 'F' ? "FAIL" : p[i].state == 'S' ? "SKIP" : "    ", i + 1, p[i].title,
             p[i].note[0] ? ": " : "", p[i].note);
    remove(STATE);
    remove(DETAIL);
    remove("REGSTEP.BAT");
    if (!hook(0))
      printf("Please take the line with REGALL.ON out of %s.\n", auto_name());
    return 0;
  }
  puts("regplan is for regall.bat");
  return 1;
}
