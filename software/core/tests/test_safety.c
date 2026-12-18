/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/safety: rule 6, slow access and gate, settings. */
#include <stdio.h>
#include "../include/isa8888/safety.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_rule6(void)
{
  isa8888_rule6 r;
  printf("rule 6\n");
  CHECK(isa8888_is_card_port(0x8246u) && isa8888_is_card_port(0x837Fu) && isa8888_is_card_port(0x8400u));
  CHECK(!isa8888_is_card_port(0x8380u) && !isa8888_is_card_port(0x839Bu) && !isa8888_is_card_port(0x83FFu));
  /* another alias block (DL380 Gen10: A000h) */
  CHECK(!isa8888_is_card_port(0xA380u) && !isa8888_is_card_port(0xA39Bu) && isa8888_is_card_port(0xA246u) &&
        isa8888_is_card_port(0xA400u) && isa8888_is_card_port(0x0380u));
  isa8888_rule6_reset(&r);
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_REFUSE, 0) == 0);
  /* DDMA window accesses are not card accesses */
  CHECK(isa8888_rule6_note(&r, 0x839Bu, 1) == 0 && !r.pending);
  /* write, then a guarded call: no read */
  CHECK(isa8888_rule6_note(&r, 0x8248u, 1) == 0 && r.pending && r.last_write_port == 0x8248u);
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_OFF, 0) == 0 && r.pending);
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_REFUSE, 0) == (ISA8888_RULE6_NO_READ | ISA8888_RULE6_REFUSED));
  CHECK(r.pending);  /* refuse keeps the state */
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_COUNT, 0) == (ISA8888_RULE6_NO_READ | ISA8888_RULE6_STOP_GAP));
  CHECK(!r.pending); /* counted once */
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_COUNT, 0) == 0);
  /* write, read (start the gap), call during the gap */
  isa8888_rule6_note(&r, 0x8248u, 1);
  CHECK(isa8888_rule6_note(&r, 0x839Bu, 0) == 0 && r.pending); /* window read is no guard */
  CHECK(isa8888_rule6_note(&r, 0x8246u, 0) == 1 && !r.pending);
  CHECK(isa8888_rule6_note(&r, 0x8246u, 0) == 0); /* a second read starts nothing */
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_REFUSE, 1) == (ISA8888_RULE6_SHORT_GAP | ISA8888_RULE6_REFUSED));
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_COUNT, 1) == (ISA8888_RULE6_SHORT_GAP | ISA8888_RULE6_STOP_GAP));
  CHECK(isa8888_rule6_check(&r, ISA8888_RULE6_REFUSE, 0) == 0);
}

static void test_slow(void)
{
  printf("slow access and gate\n");
  CHECK(isa8888_slow_access(19999, 20000, ISA8888_SLOW_LATCH, 0) == 0);
  CHECK(isa8888_slow_access(20000, 20000, ISA8888_SLOW_RECORD, 0) == ISA8888_SLOW_SEEN);
  CHECK(isa8888_slow_access(20000, 20000, ISA8888_SLOW_LATCH, 0) == (ISA8888_SLOW_SEEN | ISA8888_SLOW_LATCH_NOW));
  CHECK(isa8888_slow_access(90000, 20000, ISA8888_SLOW_LATCH, 1) == ISA8888_SLOW_SEEN);
  CHECK(isa8888_slow_gate(5, 20000, ISA8888_SLOW_LATCH) == ISA8888_GATE_GO);
  CHECK(isa8888_slow_gate(20000, 20000, ISA8888_SLOW_RECORD) == ISA8888_GATE_GO_SLOW);
  CHECK(isa8888_slow_gate(20000, 20000, ISA8888_SLOW_LATCH) == ISA8888_GATE_STOP_SLOW);
}

static void test_settings(void)
{
  printf("settings\n");
  CHECK(isa8888_safety_check_set(0, 9, 9999999, 9, 0, 1, 1) == ISA8888_SAFETY_OK);
  CHECK(isa8888_safety_check_set(0x40, 0, 0, 0, 20000, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_RULE6_MODE, 2, 0, 0, 0, 1, 1) == ISA8888_SAFETY_OK);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_RULE6_MODE, 3, 0, 0, 0, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_RULE6_MODE, 3, 0, 0, 0, 0, 1) == ISA8888_SAFETY_NOT_SUPPORTED);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_RULE6_GAP, 0, 100000, 0, 0, 1, 1) == ISA8888_SAFETY_OK);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_RULE6_GAP, 0, 100001, 0, 0, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_SLOW_MODE, 0, 0, 2, 0, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_SLOW_US, 0, 0, 0, 999, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_SLOW_US, 0, 0, 0, 1000, 1, 1) == ISA8888_SAFETY_OK);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_SET_SLOW_US, 0, 0, 0, 100001, 1, 1) == ISA8888_SAFETY_INVALID);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_CLEAR_LATCH, 0, 0, 0, 0, 1, 0) == ISA8888_SAFETY_NOT_SUPPORTED);
  CHECK(isa8888_safety_check_set(ISA8888_SAFETY_CLEAR_COUNTS, 0, 0, 0, 0, 0, 0) == ISA8888_SAFETY_OK);
}

int main(void)
{
  test_rule6();
  test_slow();
  test_settings();
  if (fails) { printf("safety: %d failed\n", fails); return 1; }
  printf("safety: all passed\n");
  return 0;
}
