/* SPDX-License-Identifier: MIT */
/*
 * pgtest - the other parts of a PicoGUS as a DOS game finds them: AdLib by its two
 * timers, CMS by its latch, the MIDI port by its answer to a reset, and the joystick's
 * four axes, counted twenty times.  A line for each that answers, PASS or FAIL; exit
 * code 0, 5 = one failed, 1 = none is there.
 *
 *   pgtest [need]     need: letters of what must be there, a c m j (a missing one fails)
 *
 * Built twice: pgtest.exe runs in real mode, pgtest4.exe in protected mode (DOS/4GW).
 * The Tandy chip cannot be read: PGPLAY T plays it, for your ears.
 */
#include <conio.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __386__
#define TICKS (*(volatile unsigned long *)0x46C)
#define WHERE "protected mode"
#else
#define TICKS (*(volatile unsigned long __far *)MK_FP(0x40, 0x6C))
#define WHERE "real mode"
#endif

static int good, bad;
static const char *need = "";

static void line(const char *what, char letter, int there, int ok, const char *how)
{
  char name[40];
  if (!there && !strchr(need, letter))
    return;
  ok = ok && there;
  ok ? ++good : ++bad;
  sprintf(name, "%s, %s", what, WHERE);
  printf("%s  %-33s %s\n", ok ? "PASS" : "FAIL", name, there ? how : "does not answer");
}

static void opl(unsigned char r, unsigned char v)
{
  int i;
  outp(0x388, r);
  for (i = 0; i < 6; ++i)
    (void)inp(0x388);
  outp(0x389, v);
  for (i = 0; i < 35; ++i)
    (void)inp(0x388);
}

static void adlib(void)
{
  static const unsigned char on[] = {
    0x20, 0x01, 0x23, 0x01, 0x40, 0x1A, 0x43, 0x00, 0x60, 0xF1, 0x63, 0xF1, 0x80, 0x77, 0x83, 0x77, 0xC0, 0x06, 0xA0, 0x59, 0xB0, 0x31
  };
  unsigned i, n, a, b, wrong = 0;
  char how[80];
  for (n = 0; n < 50; ++n) {
    opl(4, 0x60);
    opl(4, 0x80);
    a = inp(0x388) & 0xE0;
    opl(2, 0xFF);
    opl(4, 0x21);
    delay(1);
    b = inp(0x388) & 0xE0;
    opl(4, 0x60);
    opl(4, 0x80);
    if (a != 0 || b != 0xC0)
      ++wrong;
    if (n == 0 && wrong) {
      line("AdLib", 'a', 0, 0, "");
      return;
    }
  }
  for (i = 0; i < sizeof on; i += 2)
    opl(on[i], on[i + 1]);
  delay(300);
  opl(0xB0, 0x11);
  sprintf(how, "timer looked at 50 times, %u wrong, and a note", wrong);
  line("AdLib at 388h", 'a', 1, !wrong, how);
}

static void cms(void)
{
  unsigned i, wrong = 0;
  char how[80];
  for (i = 0; i < 256; ++i) {
    outp(0x226, i);
    if (inp(0x224) != 0x7F || inp(0x22A) != (int)i)
      ++wrong;
    if (i == 3 && wrong == 4) {
      line("CMS", 'c', 0, 0, "");
      return;
    }
  }
  sprintf(how, "256 values written and read back, %u wrong", wrong);
  line("CMS at 220h", 'c', 1, !wrong, how);
}

/* 0 = the answer FEh came */
static int mpu(unsigned char cmd)
{
  unsigned long t = TICKS;
  while (inp(0x331) & 0x40)
    if (TICKS - t > 4)
      return 1;
  outp(0x331, cmd);
  for (t = TICKS; TICKS - t < 4;)
    if (!(inp(0x331) & 0x80) && inp(0x330) == 0xFE)
      return 0;
  return 1;
}
static void midi_byte(unsigned char v)
{
  unsigned long t = TICKS;
  while ((inp(0x331) & 0x40) && TICKS - t < 4) {
  }
  outp(0x330, v);
}

static void midi(void)
{
  static const unsigned char note[3] = { 60, 64, 67 };
  int n, i, wrong = 0;
  char how[80];
  (void)mpu(0xFF);                      /* one in UART mode does not answer the first */
  if (mpu(0xFF)) {
    line("MIDI", 'm', 0, 0, "");
    return;
  }
  for (n = 0; n < 5; ++n) {
    wrong += mpu(0x3F);
    midi_byte(0xC0);
    midi_byte(0);
    for (i = 0; i < 2; ++i) {           /* on, off */
      int k;
      for (k = 0; k < 3; ++k) {
        midi_byte(0x90);
        midi_byte(note[k]);
        midi_byte((unsigned char)(i ? 0 : 90));
      }
      delay(100);
    }
    (void)mpu(0xFF);
    wrong += mpu(0xFF);
  }
  sprintf(how, "10 commands, %d without an answer, and 5 chords", wrong);
  line("MIDI at 330h", 'm', 1, !wrong, how);
}

#define LOOKS 20u
static int by_size(const void *a, const void *b)
{
  unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
  return x < y ? -1 : x > y;
}

static void joystick(void)
{
  static unsigned n[4][LOOKS];
  unsigned round, i, k, v = 0, axes = 0, odd = 0;
  char how[100], *p = how;
  if (inp(0x201) == 0xFF) {
    line("joystick", 'j', 0, 0, "");
    return;
  }
  for (round = 0; round < LOOKS; ++round) {
    _disable();
    outp(0x201, 0);
    for (k = 0; k < 20000u; ++k) {
      v = inp(0x201);
      if (!(v & 15))
        break;
      for (i = 0; i < 4; ++i)
        n[i][round] += v >> i & 1;
    }
    _enable();
    delay(20);
  }
  p += sprintf(p, "in the middle of %u looks", LOOKS);
  for (i = 0; i < 4; ++i) {
    unsigned mid;
    qsort(n[i], LOOKS, sizeof n[i][0], by_size);
    mid = n[i][LOOKS / 2];
    if (mid >= 20000u) {
      p += sprintf(p, " --");
      continue;
    }
    ++axes;
    p += sprintf(p, " %u", mid);
    for (k = 0; k < LOOKS; ++k)
      odd += n[i][k] > mid + mid / 5u + 2u || n[i][k] + mid / 5u + 2u < mid;
  }
  if (!axes)
    strcpy(how, "the port is there, no gamepad in the PicoGUS");
  else
    sprintf(p, ", %u far off%s", odd, odd > axes * LOOKS / 5u ? ": NOT steady, or moved" : "");
  line("joystick at 201h", 'j', 1, odd <= axes * LOOKS / 5u, how);
}

int main(int argc, char **argv)
{
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 1)
    need = argv[1];
  adlib();
  cms();
  midi();
  joystick();
  if (!good && !bad)
    puts("SKIP  PicoGUS parts          none of them answers");
  return bad ? 5 : good ? 0 : 1;
}
