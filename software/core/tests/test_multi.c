/* SPDX-License-Identifier: MIT */
/* isa8888_multi.c on a made-up card (multi_card.h). */
#include "../cards/isa8888_multi.h"
#include "multi_card.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)
typedef struct box { multi_card c; long left, n; int last_write; uint64_t us; uint8_t empty; } box;
static int b_rd(void *x, uint16_t p, uint8_t *v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->us += 2; b->last_write = 0; *v = b->empty;
  (void)mc_rd(&b->c, p & 0x3FF, v, b->us);
  return 0;
}
static int b_wr(void *x, uint16_t p, uint8_t v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->us += 2; b->last_write = 1;
  (void)mc_wr(&b->c, p & 0x3FF, v, b->us);
  return 0;
}
static uint64_t b_now(void *x) { return ((box *)x)->us; }
static isa8888_backend on(box *b) {
  isa8888_backend be;
  memset(&be, 0, sizeof(be)); memset(b, 0, sizeof(*b));
  b->left = -1; b->empty = 0xFF; b->us = 1000;
  be.ctx = b; be.port_read = b_rd; be.port_write = b_wr; be.now_us = b_now;
  return be;
}

int main(void) {
  static box b;
  static const uint8_t none[4] = {0xFF, 0x00, 0x7F, 0xF0};
  isa8888_backend be;
  isa8888_uart u;
  isa8888_lpt l;
  isa8888_game g;
  int k, rc;
  long all, j;

  for (k = 0; k < 4; ++k) {              /* an empty bus, whatever it reads */
    be = on(&b); b.empty = none[k];
    CHECK(isa8888_uart_test(&be, 0x87F8, &u) == 1 && !b.last_write);
    CHECK(isa8888_lpt_test(&be, 0x8378, &l) == 1 && !b.last_write);
    CHECK(isa8888_game_test(&be, 0x8201, &g) == 1 && !b.last_write);
  }
  for (k = 0; k < 4; ++k) {
    be = on(&b); b.c.u[1].base = 0x2F8; b.c.u[1].kind = k; b.c.u[1].dl[0] = 0x60; b.c.u[1].r[3] = 0x1A; b.c.u[1].r[4] = 0x0B;
    CHECK(isa8888_uart_test(&be, 0x87F8, &u) == 1);
    CHECK(isa8888_uart_test(&be, 0x86F8, &u) == 0 && u.kind == k && !u.lines_bad && u.sent == 264 && !u.wrong && !b.last_write);
    CHECK(u.byte_us > 1000 && u.byte_us < 1080);
    CHECK(b.c.u[1].dl[0] == 0x60 && b.c.u[1].r[3] == 0x1A && b.c.u[1].r[4] == 0x0B && !b.c.leaks && !b.c.irqs);
  }
  b.c.fast = 8; CHECK(isa8888_uart_test(&be, 0x86F8, &u) == 0 && u.byte_us < 200 && !u.wrong);
  b.c.fast = 0; b.c.no_loop = 1; CHECK(isa8888_uart_test(&be, 0x86F8, &u) == 0 && u.wrong && !b.c.leaks);
  for (k = 0; k < 2; ++k) {
    be = on(&b); b.c.lpt = 0x378; b.c.bidir = k; b.c.ctl = 0x0C; b.c.data = 0x42;
    CHECK(isa8888_lpt_test(&be, 0x8278, &l) == 1);
    CHECK(isa8888_lpt_test(&be, 0x8378, &l) == 0 && !l.wrong && l.bidir == k && l.status == 0x7F && !b.last_write);
    CHECK(b.c.data == 0x42 && b.c.ctl == 0x0C && !b.c.strobes && !b.c.irqs && !b.c.resets);
  }
  b.c.cut = 0x40; CHECK(isa8888_lpt_test(&be, 0x8378, &l) == 0 && l.wrong == 128);
  be = on(&b); b.c.game = 1;
  CHECK(isa8888_game_test(&be, 0x8201, &g) == 1);
  b.c.stick = 3;
  CHECK(isa8888_game_test(&be, 0x8201, &g) == 0 && g.us[0] >= 290 && g.us[0] < 320 && g.us[1] >= 490 && g.us[1] < 520 && !g.us[2] && !g.us[3] && !b.last_write);
  /* an access that fails ends it, wherever */
  for (k = 0; k < 3; ++k)
    for (all = -1, j = -1; j < all || all < 0; j += j < 300 ? 1 : 41) {
      be = on(&b); b.c.u[0].base = 0x3F8; b.c.u[0].kind = 3; b.c.lpt = 0x378; b.c.game = 1; b.c.stick = 15; b.left = j;
      rc = k == 0 ? isa8888_uart_test(&be, 0x87F8, &u) : k == 1 ? isa8888_lpt_test(&be, 0x8378, &l) : isa8888_game_test(&be, 0x8201, &g);
      if (j < 0) { CHECK(rc == 0); all = b.n; } else CHECK(rc == -1 && b.n == j);
    }
  printf("test_multi: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
