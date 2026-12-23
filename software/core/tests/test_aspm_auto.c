/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/aspm_auto: the four fast/slow combinations, what
   blocks a switch, clock wrap, giving up, and a random run that checks the
   rules on every step. */
#include <stdio.h>
#include <string.h>
#include "../include/isa8888/aspm_auto.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* A link with a caller that behaves as the driver does: one timer, started
   after a use when it is not running. */
typedef struct sim {
  isa8888_aspm_auto a;
  uint32_t now, timer;
  int timer_on, link_on;
  unsigned block, offs, ons;
} sim;

static void init(sim *s, uint32_t busy, uint32_t idle, uint32_t now)
{
  memset(s, 0, sizeof(*s));
  s->now = now;
  s->link_on = 1;
  isa8888_aspm_enable(&s->a, busy, idle, 0, now);
}

static void step(sim *s)   /* one ms */
{
  uint32_t next;
  s->now++;
  if (!s->timer_on || s->now != s->timer)
    return;
  s->timer_on = 0;
  if (isa8888_aspm_tick(&s->a, s->now, 0, s->block, &next)) {
    CHECK(!s->block);
    s->link_on = 1;
    s->ons++;
    isa8888_aspm_did_on(&s->a, 1);
  } else if (next) {
    s->timer_on = 1;
    s->timer = s->now + next;
  }
}

static void run(sim *s, uint32_t ms) { while (ms--) step(s); }

static void use(sim *s)
{
  if (!isa8888_aspm_active(&s->a))
    return;
  if (isa8888_aspm_use(&s->a, s->now, s->block)) {
    CHECK(!s->block);
    s->link_on = 0;
    s->offs++;
    isa8888_aspm_did_off(&s->a, 1);
  }
  isa8888_aspm_used(&s->a, s->now);
  if (!s->timer_on) {
    s->timer_on = 1;
    s->timer = s->now + (s->a.enabled ? s->a.idle_ms : 1);
  }
}

static void test_combos(void)
{
  static const uint32_t t[2] = { 0, 500 }, q[2] = { 20, 3000 };
  static const uint32_t starts[2] = { 1000, 0xFFFFFF00ul };   /* the second wraps */
  unsigned i, j, k;
  printf("off fast/slow, on fast/slow\n");
  for (k = 0; k < 2; ++k)
    for (i = 0; i < 2; ++i)
      for (j = 0; j < 2; ++j) {
        sim s;
        uint32_t n;
        init(&s, t[i], q[j], starts[k]);
        use(&s); run(&s, q[j] + 5);      /* past the burst that enable starts */
        CHECK(s.link_on);
        s.offs = s.ons = 0;
        for (n = 0; n < 2000; ++n) {     /* an access every 10 ms, 20 s */
          use(&s);
          CHECK(s.link_on == (n * 10 < t[i]));
          run(&s, 10);
        }
        CHECK(s.offs == 1 && s.ons == 0);
        run(&s, q[j] - 11);
        CHECK(!s.link_on);
        run(&s, 2);
        CHECK(s.link_on && s.ons == 1 && !s.timer_on);   /* and nothing left running */
      }
}

static void test_sparse(void)
{
  sim s;
  int n;
  printf("single accesses far apart never reach a slow off\n");
  init(&s, 500, 100, 0);
  for (n = 0; n < 50; ++n) { use(&s); run(&s, 1000); }
  CHECK(s.offs == 0 && s.link_on);
}

static void test_blocks(void)
{
  sim s;
  printf("DMA, pending write, gap, stop\n");
  init(&s, 0, 50, 0);
  s.block = ISA8888_ASPM_BLOCK_DMA;
  use(&s);
  CHECK(s.offs == 0 && s.a.wait_dma == 1);
  s.block = 0;
  use(&s);
  CHECK(s.offs == 1);
  s.block = ISA8888_ASPM_BLOCK_DMA;    /* a long transfer with no calls: in use */
  run(&s, 5000);
  CHECK(!s.link_on && s.timer_on);
  s.block = 0;
  run(&s, 101);                        /* ends by itself (interrupt): the timer sees it */
  CHECK(s.link_on);

  use(&s);
  s.block = ISA8888_ASPM_BLOCK_WRITE;
  run(&s, 1000);
  CHECK(!s.link_on && !s.timer_on && s.a.wait_write == 1);   /* no polling */
  s.block = 0;
  use(&s); run(&s, 51);
  CHECK(s.link_on);

  use(&s);
  s.block = ISA8888_ASPM_BLOCK_GAP;
  run(&s, 60);
  CHECK(!s.link_on && s.timer_on && s.a.wait_gap >= 1);
  s.block = 0;
  run(&s, 21);
  CHECK(s.link_on);

  use(&s);
  s.block = ISA8888_ASPM_BLOCK_STOP | ISA8888_ASPM_BLOCK_WRITE;
  run(&s, 1000);
  CHECK(!s.link_on && !s.timer_on && s.a.wait_stop == 1);
}

static void test_enable(void)
{
  isa8888_aspm_auto a;
  sim s;
  uint32_t next;
  printf("enable with ASPM off, disable, in use, giving up\n");
  init(&s, 0, 50, 0);
  s.link_on = 0;
  isa8888_aspm_enable(&s.a, 0, 50, 1, 0);
  use(&s);
  CHECK(s.offs == 0);                  /* already off */
  run(&s, 51);
  CHECK(s.link_on);

  use(&s);                             /* off; then disable: back at the next tick */
  CHECK(!s.link_on);
  isa8888_aspm_disable(&s.a);
  CHECK(isa8888_aspm_active(&s.a));
  CHECK(isa8888_aspm_tick(&s.a, s.now, 0, 0, &next) == 1);
  isa8888_aspm_did_on(&s.a, 1);
  CHECK(!isa8888_aspm_active(&s.a) && !s.a.failed);

  memset(&a, 0, sizeof(a));
  isa8888_aspm_enable(&a, 0, 50, 0, 0);
  CHECK(isa8888_aspm_use(&a, 10, 0) == 1);
  isa8888_aspm_did_off(&a, 1);
  CHECK(isa8888_aspm_tick(&a, 500, 1, 0, &next) == 0 && next == 50);   /* a long call */
  CHECK(isa8888_aspm_tick(&a, 549, 0, 0, &next) == 0 && next == 1);
  CHECK(isa8888_aspm_tick(&a, 550, 0, 0, &next) == 1);
  isa8888_aspm_did_on(&a, 0);
  CHECK(a.failed && !isa8888_aspm_active(&a));
  isa8888_aspm_enable(&a, 0, 50, 0, 0);
  CHECK(!a.failed && isa8888_aspm_use(&a, 0, 0) == 1);
  isa8888_aspm_did_off(&a, 0);
  CHECK(a.failed && !isa8888_aspm_active(&a) && !isa8888_aspm_use(&a, 1, 0));

  CHECK(isa8888_aspm_times_ok(0, 1) && isa8888_aspm_times_ok(600000ul, 600000ul));
  CHECK(!isa8888_aspm_times_ok(0, 0) && !isa8888_aspm_times_ok(600001ul, 1) && !isa8888_aspm_times_ok(0, 600001ul));
}

static uint32_t rnd_state = 12345;
static uint32_t rnd(uint32_t n)
{
  rnd_state = rnd_state * 1103515245ul + 12345ul;
  return ((rnd_state >> 16) & 0x7FFFul) % n;
}

static void test_random(void)
{
  unsigned r;
  printf("random traffic\n");
  for (r = 0; r < 300; ++r) {
    sim s;
    uint32_t busy = rnd(3) ? rnd(200) : 0, idle = 1 + rnd(200), last;
    unsigned n;
    init(&s, busy, idle, rnd(2) ? 0xFFFFF000ul : rnd(1000));
    for (n = 0; n < 200; ++n) {
      unsigned burst = 1 + rnd(20);
      while (burst--) {
        s.block = rnd(4) ? 0 : 1u << rnd(4);
        use(&s);
        last = s.now;
        run(&s, rnd(idle));
        if (!s.a.held) CHECK(s.link_on);
        if (!s.link_on) CHECK(s.timer_on || s.block || s.now - last < idle);   /* never stuck off */
      }
      s.block = 0;
      use(&s);
      run(&s, idle + 2 * ISA8888_ASPM_RETRY_MS + 1);
      CHECK(s.link_on && s.offs == s.ons);
    }
  }
}

int main(void)
{
  test_combos();
  test_sparse();
  test_blocks();
  test_enable();
  test_random();
  printf(fails ? "aspm_auto: %d FAILED\n" : "aspm_auto: all passed\n", fails);
  return fails ? 1 : 0;
}
