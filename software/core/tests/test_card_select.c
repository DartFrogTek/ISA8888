/* SPDX-License-Identifier: MIT */
/* Host tests for the card selector (IT8888_CARD, it8888ctl card=). */
#include <stdio.h>
#include <string.h>
#include "../backends/win32/isa8888_backend_win32.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
  static const char *const bad[] = {"", "0", "3", "28", "28.", ".3", "28.2", "1:28.3", "0:28", "0:28.3.1", "0:0:28.3", "28.3x",
                                    "asm", "asm10833", "it8888", "a", "-1", "4294967297", "28:3", " 1"};
  isa8888_card_id a, i, none;
  unsigned k;
  memset(&a, 0, sizeof(a));
  a.number = 1; a.have_root = a.have_bridge = 1; a.root_dev = 28; a.root_fn = 1; a.bridge_vendor = 0x1B21; a.bridge_device = 0x1080;
  i = a;
  i.number = 2; i.root_fn = 3; i.bridge_vendor = 0x1283; i.bridge_device = 0x8893;
  memset(&none, 0, sizeof(none));
  none.number = 1;
  CHECK(isa8888_card_match("1", &a) && !isa8888_card_match("1", &i) && isa8888_card_match("2", &i));
  CHECK(isa8888_card_match("28.1", &a) && !isa8888_card_match("28.1", &i));
  CHECK(isa8888_card_match("28.3", &i) && isa8888_card_match("0:28.3", &i) && !isa8888_card_match("0:28.3", &a));
  CHECK(isa8888_card_match("asm1083", &a) && isa8888_card_match("ASM1085", &a) && !isa8888_card_match("asm1083", &i));
  CHECK(isa8888_card_match("it8893", &i) && isa8888_card_match("IT8893", &i) && !isa8888_card_match("it8893", &a));
  CHECK(!isa8888_card_match("it8892", &i));
  CHECK(isa8888_card_match("1", &none) && !isa8888_card_match("0.0", &none) && !isa8888_card_match("asm1083", &none));
  for (k = 0; k < sizeof(bad) / sizeof(bad[0]); ++k)
    if (isa8888_card_match(bad[k], &a) || isa8888_card_match(bad[k], &i)) { printf("  FAIL '%s' matched\n", bad[k]); fails++; }
  printf(fails ? "card_select: %d FAILED\n" : "card_select: all passed\n", fails);
  return fails ? 1 : 0;
}
