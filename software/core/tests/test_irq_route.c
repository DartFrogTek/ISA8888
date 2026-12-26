/* SPDX-License-Identifier: MIT */
/* core/hw/irq_route.c: the pin turn and the _PRT lookup. */
#include "../include/isa8888/irq_route.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

static uint8_t b[4096];
static uint32_t n;
static void p16(uint32_t v) { b[n++] = (uint8_t)v; b[n++] = (uint8_t)(v >> 8); }
static void p32(uint32_t v) { p16(v & 0xFFFFu); p16(v >> 16); }
static void num(uint32_t v) { p16(0); p16(4); p32(v); }
static void entry(uint32_t dev, uint32_t pin, const char *link, uint32_t gsi)
{
  uint32_t at;
  p16(3); at = n; p16(0);
  num((dev << 16) | 0xFFFFu);
  num(pin);
  if (link) { uint32_t l = (uint32_t)strlen(link) + 1u; p16(1); p16(l); memcpy(b + n, link, l); n += l; }
  else num(0);
  num(gsi);
  b[at] = (uint8_t)(n - at - 2); b[at + 1] = (uint8_t)((n - at - 2) >> 8);
}

int main(void)
{
  uint32_t g = 0, i;
  unsigned pin;
  /* the card is device 1 behind an ASM1083 (device 0) below a root port: INTB# at the root port */
  pin = isa8888_pin_above(0, 1);
  CHECK(pin == 1);
  CHECK(isa8888_pin_above(3, 2) == 1);
  CHECK(isa8888_pin_above(2, 31) == 1);
  /* a root port's table, as an Intel PC has it for its second port */
  entry(0, 0, NULL, 17); entry(0, 1, NULL, 18); entry(0, 2, NULL, 19); entry(0, 3, NULL, 16);
  CHECK(isa8888_prt_find(b, n, 4, 0, pin, &g) == ISA8888_PRT_FOUND && g == 18);
  CHECK(isa8888_prt_find(b, n, 4, 0, 3, &g) == ISA8888_PRT_FOUND && g == 16);
  CHECK(isa8888_prt_find(b, n, 4, 1, 0, &g) == ISA8888_PRT_NONE);
  /* cut anywhere: never found past the end, never read past it */
  for (i = 0; i < n; ++i) {
    int r = isa8888_prt_find(b, i, 4, 0, 3, &g);
    CHECK(r == ISA8888_PRT_BROKEN);
  }
  CHECK(isa8888_prt_find(b, n, 5, 7, 0, &g) == ISA8888_PRT_BROKEN);
  CHECK(isa8888_prt_find(b, 0, 0, 0, 0, &g) == ISA8888_PRT_NONE);
  /* link devices */
  n = 0;
  entry(4, 0, "\\_SB.LNKA", 0); entry(4, 1, NULL, 21);
  CHECK(isa8888_prt_find(b, n, 2, 4, 0, &g) == ISA8888_PRT_LINK);
  CHECK(isa8888_prt_find(b, n, 2, 4, 1, &g) == ISA8888_PRT_FOUND && g == 21);
  /* not a table */
  n = 0; num(5);
  CHECK(isa8888_prt_find(b, n, 1, 0, 0, &g) == ISA8888_PRT_BROKEN);
  printf("test_irq_route: %s\n", bad ? "FAILED" : "all passed");
  return bad != 0;
}
