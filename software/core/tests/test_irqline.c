/* SPDX-License-Identifier: MIT */
/* isa8888_irqline: when the host's interrupt line may come on again. */
#include <stdio.h>
#include <string.h>
#include "../cards/isa8888_irqline.h"

static int bad, checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

int main(void) {
  isa8888_irqline l;
  memset(&l, 0, sizeof(l));
  /* card served, then the end-of-interrupt */
  isa8888_irqline_used(&l, 5); /* before any interrupt: not counted */
  CHECK(isa8888_irqline_fired(&l) == 1 && !l.used);
  CHECK(isa8888_irqline_fired(&l) == 0);
  CHECK(!isa8888_irqline_done(&l, 1e9)); /* no end-of-interrupt, no line */
  isa8888_irqline_used(&l, 100);
  isa8888_irqline_served(&l, 110);
  CHECK(!isa8888_irqline_done(&l, 159));
  CHECK(isa8888_irqline_done(&l, 160) == 1);
  CHECK(!isa8888_irqline_done(&l, 170));
  /* end-of-interrupt first: wait for the card access and the pause after it */
  CHECK(isa8888_irqline_fired(&l) == 1);
  isa8888_irqline_served(&l, 1000);
  CHECK(!isa8888_irqline_done(&l, 1300));
  isa8888_irqline_used(&l, 1300);
  isa8888_irqline_used(&l, 1340);
  CHECK(!isa8888_irqline_done(&l, 1389));
  CHECK(isa8888_irqline_done(&l, 1390) == 1);
  /* a guest that never stops, or never starts, using the card: the limit */
  CHECK(isa8888_irqline_fired(&l) == 1);
  isa8888_irqline_served(&l, 2000);
  isa8888_irqline_used(&l, 2990);
  CHECK(!isa8888_irqline_done(&l, 2999));
  CHECK(isa8888_irqline_done(&l, 3000) == 1 && l.untouched == 0);
  CHECK(isa8888_irqline_fired(&l) == 1);
  isa8888_irqline_served(&l, 4000);
  CHECK(!isa8888_irqline_done(&l, 4999));
  CHECK(isa8888_irqline_done(&l, 5000) == 1 && l.untouched == 1);
  CHECK(l.raised == 4 && l.resumed == 4);
  printf("test_irqline: %d checks, %d failed\n", checks, bad);
  return bad != 0;
}
