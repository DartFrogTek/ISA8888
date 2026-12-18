/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/ddma: request checks, mode bytes, arm and finish
   writes, window config, read and unmask rules. */
#include <stdio.h>
#include "../include/isa8888/ddma.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int plan_is(const isa8888_ddma_plan *p, const uint8_t *pairs, int n)
{
  int i;
  if (p->count != n) return 0;
  for (i = 0; i < n; ++i)
    if (p->w[i].offset != pairs[2 * i] || p->w[i].value != pairs[2 * i + 1]) return 0;
  return 1;
}

static void test_checks(void)
{
  uint32_t ch;
  printf("request checks\n");
  for (ch = 0; ch < 10; ++ch)
    CHECK(isa8888_ddma_channel_valid(ch) == (ch <= 7 && ch != 4));
  CHECK(isa8888_ddma_check_request(1, 2, 4096, 0, 65536) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_request(4, 2, 1, 0, 16) == ISA8888_DDMA_BAD_CHANNEL);
  CHECK(isa8888_ddma_check_request(8, 2, 1, 0, 16) == ISA8888_DDMA_BAD_CHANNEL);
  CHECK(isa8888_ddma_check_request(1, 3, 1, 0, 16) == ISA8888_DDMA_BAD_DIRECTION);
  CHECK(isa8888_ddma_check_request(1, 0, 1, 0, 16) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_request(1, 1, 0, 0, 16) == ISA8888_DDMA_BAD_COUNT);
  CHECK(isa8888_ddma_check_request(1, 1, 0x10000ul, 0, 0x20000ul) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_request(1, 1, 0x10001ul, 0, 0x20000ul) == ISA8888_DDMA_BAD_COUNT);
  CHECK(isa8888_ddma_check_request(1, 1, 16, 0, 16) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_request(1, 1, 1, 16, 16) == ISA8888_DDMA_BAD_RANGE);
  CHECK(isa8888_ddma_check_request(1, 1, 8, 9, 16) == ISA8888_DDMA_BAD_RANGE);
  CHECK(isa8888_ddma_check_request(1, 1, 8, 8, 16) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_request(1, 1, 1, 0xFFFFFFFFul, 16) == ISA8888_DDMA_BAD_RANGE);
  CHECK(isa8888_ddma_check_address(0x00FFFFFFul, 0) == ISA8888_DDMA_OK);
  CHECK(isa8888_ddma_check_address(0x01000000ul, 0) == ISA8888_DDMA_BAD_ADDRESS);
  CHECK(isa8888_ddma_check_address(0xFFFFFFFFul, 1) == ISA8888_DDMA_OK);
}

static void test_mode(void)
{
  printf("mode bytes\n");
  CHECK(isa8888_ddma_mode(1, ISA8888_DDMA_DIR_RAM_TO_ISA, 0) == 0x49);
  CHECK(isa8888_ddma_mode(2, ISA8888_DDMA_DIR_ISA_TO_RAM, 0) == 0x46);
  CHECK(isa8888_ddma_mode(5, ISA8888_DDMA_DIR_RAM_TO_ISA, 0) == 0x49);
  CHECK(isa8888_ddma_mode(3, ISA8888_DDMA_DIR_VERIFY, 0) == 0x43);
  CHECK(isa8888_ddma_mode(1, ISA8888_DDMA_DIR_RAM_TO_ISA, 1) == 0x59);
}

static void test_plans(void)
{
  isa8888_ddma_plan p;
  isa8888_ddma_arm a;
  printf("arm and finish writes\n");
  /* it8888vdma / DOS order: master clear, address, count, command, mode, unmask */
  a.address = 0x00123456ul; a.count = 4096; a.command = ISA8888_DDMA_COMMAND_NORMAL;
  a.mode = 0x49; a.flags = ISA8888_DDMA_ARM_MASTER_CLEAR | ISA8888_DDMA_ARM_UNMASK; a.mask_value = 0;
  isa8888_ddma_plan_arm(&p, &a);
  {
    static const uint8_t want[] = { 0xD,0x00, 0x0,0x56, 0x1,0x34, 0x2,0x12, 0x3,0x00,
                                    0x4,0xFF, 0x5,0x0F, 0x8,0x00, 0xB,0x49, 0xF,0x00 };
    CHECK(plan_is(&p, want, 10));
  }
  a.flags = 0; a.count = 0x10000ul; a.address = 0xFEDCBA98ul;
  isa8888_ddma_plan_arm(&p, &a);
  {
    static const uint8_t want[] = { 0x0,0x98, 0x1,0xBA, 0x2,0xDC, 0x3,0xFE,
                                    0x4,0xFF, 0x5,0xFF, 0x8,0x00, 0xB,0x49 };
    CHECK(plan_is(&p, want, 8));
  }
  /* dftfdc order: mask 04, master clear, command, address, count, mode, unmask */
  a.address = 0x0001F000ul; a.count = 512; a.mode = 0x46; a.mask_value = ISA8888_DDMA_MASK_SET_LEGACY;
  a.flags = ISA8888_DDMA_ARM_PRE_MASK | ISA8888_DDMA_ARM_MASTER_CLEAR |
            ISA8888_DDMA_ARM_COMMAND_FIRST | ISA8888_DDMA_ARM_UNMASK;
  isa8888_ddma_plan_arm(&p, &a);
  {
    static const uint8_t want[] = { 0xF,0x04, 0xD,0x00, 0x8,0x00, 0x0,0x00, 0x1,0xF0, 0x2,0x01,
                                    0x3,0x00, 0x4,0xFF, 0x5,0x01, 0xB,0x46, 0xF,0x00 };
    CHECK(plan_is(&p, want, 11));
  }
  isa8888_ddma_plan_finish(&p, ISA8888_DDMA_MASK_SET_LEGACY);
  {
    static const uint8_t want[] = { 0xF,0x04, 0xD,0x00 };
    CHECK(plan_is(&p, want, 2));
  }
  isa8888_ddma_plan_finish(&p, ISA8888_DDMA_MASK_SET);
  CHECK(p.count == 2 && p.w[0].value == 0x01);
}

static void test_rules(void)
{
  printf("window config, read and unmask rules\n");
  CHECK(isa8888_ddma_window_cfg(0x88A0u, 0x0001F000ul) == 0x88A1u);
  CHECK(isa8888_ddma_window_cfg(0x88A7u, 0x01000000ul) == 0x88A9u);
  CHECK(isa8888_ddma_window_read_blocked(1, 1, 1));
  CHECK(!isa8888_ddma_window_read_blocked(1, 1, 3));
  CHECK(!isa8888_ddma_window_read_blocked(0, 1, 1));
  CHECK(isa8888_ddma_unmask_allowed(0x0Au, 1) && isa8888_ddma_unmask_allowed(0x0Au, 3));
  CHECK(!isa8888_ddma_unmask_allowed(0x0Au, 2) && !isa8888_ddma_unmask_allowed(0x0Au, 0));
  CHECK(!isa8888_ddma_unmask_allowed(0xFFu, 4) && !isa8888_ddma_unmask_allowed(0xFFFFu, 8));
}

int main(void)
{
  test_checks();
  test_mode();
  test_plans();
  test_rules();
  if (fails) { printf("ddma: %d failed\n", fails); return 1; }
  printf("ddma: all passed\n");
  return 0;
}
