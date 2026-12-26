/* SPDX-License-Identifier: MIT */
/* isa8888_irqwire: one interrupt line for several cards. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_irqwire.h"

static int bad, checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

/* The cards, the wire and the host's line off/on. */
typedef struct sim {
  isa8888_irqwire w;
  int asks[3], jumper[3], later[3], masked[3];
  int foreign;         /* something else holds the wire */
  int line_on, pending;
  unsigned looks[3], resumes;
  double t;
} sim;

static int look(void *c, unsigned i) {
  sim *s = (sim *)c;
  s->looks[i]++;
  if (s->later[i]) return ISA8888_IRQLOOK_LATER;
  return !s->asks[i] ? ISA8888_IRQLOOK_QUIET : s->masked[i] ? ISA8888_IRQLOOK_MASKED : ISA8888_IRQLOOK_ASKS;
}
static void start(sim *s, unsigned cards) {
  unsigned i;
  memset(s, 0, sizeof(*s));
  for (i = 0; i < 3; ++i) s->jumper[i] = 1;
  s->line_on = 1;
  isa8888_irqwire_init(&s->w, cards, 0);
}
static void step(sim *s, double us) {
  int i, level = s->foreign;
  s->t += us;
  for (i = 0; i < 3; ++i) level |= s->asks[i] && s->jumper[i] && !s->masked[i];
  if (level && s->line_on) { s->line_on = 0; s->pending = 1; }
  if (s->pending) { s->pending = 0; isa8888_irqwire_fired(&s->w, s->t); }
  if (isa8888_irqwire_step(&s->w, s->t, s->t / 1000.0, look, s)) { CHECK(!s->line_on); s->line_on = 1; s->resumes++; }
}
static void run(sim *s, double us) { double e = s->t + us; while (s->t < e) step(s, 100); }

int main(void) {
  sim s;
  unsigned i, n;

  /* quiet: only the check every 50 ms */
  start(&s, 2);
  run(&s, 1e6);
  CHECK(s.w.fired == 0 && s.looks[0] >= 18 && s.looks[0] <= 21);

  /* one card asks: both are looked at, only that one counts, the line comes on when it is served */
  start(&s, 2);
  run(&s, 1000);
  s.asks[1] = 1;
  step(&s, 100);
  CHECK(s.w.fired == 1 && s.w.count[1] == 1 && s.w.count[0] == 0 && s.looks[0] == 1 && s.looks[1] == 1 && !s.line_on);
  run(&s, 1000);
  CHECK(!s.line_on && s.w.count[1] == 1);
  s.asks[0] = 1; /* the other one while the line is off */
  run(&s, 300);
  CHECK(s.w.count[0] == 1);
  s.asks[1] = 0;
  run(&s, 1000);
  CHECK(!s.line_on);
  s.asks[0] = 0;
  run(&s, 300);
  CHECK(s.line_on && s.resumes == 1 && s.w.nobody == 0);

  /* not served for a second: looked at every ms, not every 0.2 ms */
  start(&s, 1);
  s.asks[0] = 1;
  run(&s, 1e6);
  CHECK(s.looks[0] > 900 && s.looks[0] < 1100 && s.w.count[0] == 1 && !s.line_on);

  /* a floppy controller holds the wire for 3 ms */
  start(&s, 2);
  run(&s, 1000);
  s.foreign = 1;
  run(&s, 3000);
  s.foreign = 0;
  run(&s, 10000);
  CHECK(s.line_on && s.w.nobody >= 1 && s.w.nobody <= 3 && !s.w.count[0] && !s.w.count[1]);
  /* a card that asks in that time does not wait for longer than 1 ms */
  s.foreign = 1;
  run(&s, 500);
  s.asks[0] = 1;
  run(&s, 1100);
  CHECK(s.w.count[0] == 1);
  s.asks[0] = s.foreign = 0;
  run(&s, 5000);
  CHECK(s.line_on);

  /* it never lets go: few interrupts, and the cards are still served */
  start(&s, 2);
  s.foreign = 1;
  run(&s, 1e6);
  CHECK(s.w.fired < 30 && s.looks[0] > 900 && !s.w.polled[0]);
  s.asks[1] = 1;
  run(&s, 1100);
  CHECK(s.w.count[1] == 1);

  /* a jumper is off: three misses, then polled, and the other card is not touched by it */
  start(&s, 2);
  s.jumper[0] = 0;
  for (i = 0; i < 20 && !s.w.polled[0]; ++i) {
    s.asks[0] = 1;
    run(&s, 60000);
    s.asks[0] = 0;
    run(&s, 30000);
  }
  CHECK(s.w.polled[0] && !s.w.polled[1] && s.w.missed == 3);
  n = s.looks[0];
  run(&s, 1e6);
  CHECK(s.looks[0] == n);
  s.asks[1] = 1;
  step(&s, 100);
  CHECK(s.w.count[1] == 1);

  /* the same while the other card interrupts every 20 ms */
  start(&s, 2);
  s.jumper[0] = 0;
  for (i = 0; i < 3000 && !s.w.polled[0]; ++i) {
    s.asks[1] = 1;
    run(&s, 300);
    s.asks[0] = s.asks[1] = 0;
    run(&s, 3000);
    s.asks[0] = 1;
    run(&s, 17000);
  }
  CHECK(s.w.polled[0] && !s.w.polled[1]);

  /* it asks, with its interrupt switched off on the card: no miss */
  start(&s, 1);
  s.asks[0] = s.masked[0] = 1;
  run(&s, 1e6);
  CHECK(!s.w.polled[0] && !s.w.missed);

  /* it cannot be read (an upload runs): the line waits */
  start(&s, 1);
  s.asks[0] = s.later[0] = 1;
  run(&s, 5000);
  CHECK(s.w.fired == 1 && !s.line_on && !s.w.count[0]);
  s.later[0] = 0;
  run(&s, 300);
  CHECK(s.w.count[0] == 1);

  /* at random: every request is seen within 1.2 ms, none is lost, nobody is taken for a missing jumper */
  start(&s, 2);
  srand(1);
  {
    double since[2] = {-1, -1}, most = 0, off_at = -1;
    unsigned made[2] = {0, 0}, seen[2] = {0, 0}, before[2];
    long k;
    for (k = 0; k < 3000000; ++k) {
      before[0] = s.w.count[0]; before[1] = s.w.count[1];
      step(&s, 100);
      for (i = 0; i < 2; ++i) {
        if (s.w.count[i] != before[i] || (since[i] >= 0 && (s.w.asked & (1u << i)) && s.w.off)) {
          if (since[i] >= 0) { if (s.t - since[i] > most) most = s.t - since[i]; since[i] = -1; ++seen[i]; }
        }
        if (s.asks[i] && since[i] < 0 && rand() % 4 == 0) s.asks[i] = 0;
        else if (!s.asks[i] && since[i] < 0 && rand() % 100 == 0) { s.asks[i] = 1; since[i] = s.t; ++made[i]; s.w.asked &= ~(1u << i); }
      }
      if (off_at < 0 && rand() % 2000 == 0) { s.foreign = 1; off_at = s.t + rand() % 3000; }
      if (off_at >= 0 && s.t > off_at) { s.foreign = 0; off_at = -1; }
    }
    CHECK(made[0] - seen[0] <= 1 && made[1] - seen[1] <= 1 && made[0] > 20000);
    CHECK(most <= 1200);
    CHECK(!s.w.polled[0] && !s.w.polled[1] && !s.w.missed);
    printf("irqwire: %u and %u requests in %.0f s, the longest wait %.0f us, %u interrupts by neither card\n",
           made[0], made[1], s.t / 1e6, most, s.w.nobody);
  }
  printf("irqwire: %d checks, %d failed\n", checks, bad);
  return bad != 0;
}
