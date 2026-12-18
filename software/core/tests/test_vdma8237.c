/* SPDX-License-Identifier: MIT */
/* Host tests for hw/vdma8237.c: the 8237 shadow. */
#include <stdio.h>
#include "../include/isa8888/vdma8237.h"

static int failures;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
      ++failures;                                                       \
    }                                                                   \
  } while (0)

static void out(isa8888_vdma *s, uint16_t port, uint8_t v) { CHECK(isa8888_vdma_out(s, port, v) == ISA8888_VDMA_OK); }

static void test_reset(void)
{
  isa8888_vdma s;
  unsigned i;
  isa8888_vdma_reset(&s);
  for (i = 0; i < 8; ++i)
    CHECK(s.ch[i].masked == 1);
  CHECK(isa8888_vdma_in(&s, 0x0F) == 0x0F);
  CHECK(isa8888_vdma_in(&s, 0xDE) == 0x0E);
  CHECK(s.flipflop0 == 0 && s.flipflop1 == 0);
}

/* The sequence a Sound Blaster driver uses for an 8-bit playback on DMA 1. */
static void test_sb_channel1(void)
{
  isa8888_vdma s;
  isa8888_vdma_request r;
  isa8888_vdma_reset(&s);
  out(&s, 0x0A, 0x05);              /* mask ch1 */
  out(&s, 0x0C, 0x00);              /* clear flip-flop */
  out(&s, 0x0B, 0x49);              /* single, increment, read (memory -> card), ch1 */
  out(&s, 0x02, 0x34);              /* address 1234h */
  out(&s, 0x02, 0x12);
  out(&s, 0x83, 0x05);              /* page 5 */
  out(&s, 0x03, 0xFF);              /* count 0FFFh -> 4096 bytes */
  out(&s, 0x03, 0x0F);
  out(&s, 0x0A, 0x01);              /* unmask ch1 */
  CHECK(isa8888_vdma_request_for(&s, 1, &r) == 0);
  CHECK(r.channel == 1);
  CHECK(r.legacy_addr == 0x51234ul);
  CHECK(r.byte_count == 4096);
  CHECK(r.direction == ISA8888_DMA_DIR_RAM_TO_ISA);
  CHECK(r.masked == 0);
  CHECK(r.is16bit == 0);
  CHECK(r.mode == 0x49);
  CHECK(isa8888_vdma_in(&s, 0x0F) == 0x0D);
  CHECK(isa8888_vdma_in(&s, 0x83) == 0x05);
}

/* Channel 5: 16-bit, word address and count.  The old DOS decode lost these
   writes (rel % 8 sent C4h/C6h to the control switch). */
static void test_16bit_channel5(void)
{
  isa8888_vdma s;
  isa8888_vdma_request r;
  isa8888_vdma_reset(&s);
  out(&s, 0xD4, 0x05);              /* mask ch5 */
  out(&s, 0xD8, 0x00);              /* clear flip-flop */
  out(&s, 0xD6, 0x45);              /* single, write (card -> memory), ch5 */
  out(&s, 0xC4, 0x00);              /* word address 8000h */
  out(&s, 0xC4, 0x80);
  out(&s, 0x8B, 0x02);              /* page 2 */
  out(&s, 0xC6, 0xFF);              /* count 01FFh words -> 1024 bytes */
  out(&s, 0xC6, 0x01);
  out(&s, 0xD4, 0x01);              /* unmask ch5 */
  CHECK(isa8888_vdma_request_for(&s, 5, &r) == 0);
  CHECK(r.legacy_addr == (((uint32_t)0x02 << 16) | 0x8000u) << 1);
  CHECK(r.byte_count == 1024);
  CHECK(r.direction == ISA8888_DMA_DIR_ISA_TO_RAM);
  CHECK(r.is16bit == 1);
  CHECK(r.masked == 0);
  CHECK(isa8888_vdma_in(&s, 0xDE) == 0x0C);
}

static void test_channel7_and_6(void)
{
  isa8888_vdma s;
  isa8888_vdma_reset(&s);
  out(&s, 0xD8, 0);
  out(&s, 0xCC, 0x11);              /* ch7 address */
  out(&s, 0xCC, 0x22);
  out(&s, 0xCE, 0x33);              /* ch7 count */
  out(&s, 0xCE, 0x44);
  out(&s, 0xC8, 0x55);              /* ch6 address */
  out(&s, 0xC8, 0x66);
  CHECK(s.ch[7].base_addr == 0x2211 && s.ch[7].cur_addr == 0x2211);
  CHECK(s.ch[7].base_count == 0x4433 && s.ch[7].cur_count == 0x4433);
  CHECK(s.ch[6].base_addr == 0x6655);
  CHECK(s.ch[5].base_addr == 0 && s.ch[4].base_addr == 0);
}

/* A current register follows its base one only on the high-byte write. */
static void test_flipflop(void)
{
  isa8888_vdma s;
  isa8888_vdma_reset(&s);
  out(&s, 0x00, 0xAA);
  CHECK(s.ch[0].base_addr == 0x00AA && s.ch[0].cur_addr == 0);
  CHECK(s.flipflop0 == 1);
  out(&s, 0x0C, 0);                 /* clear: the next write is a low byte again */
  out(&s, 0x00, 0xBB);
  CHECK(s.ch[0].base_addr == 0x00BB);
  out(&s, 0x00, 0xCC);
  CHECK(s.ch[0].base_addr == 0xCCBB && s.ch[0].cur_addr == 0xCCBB);
  CHECK(s.flipflop1 == 0);          /* the 16-bit controller has its own */
}

static void test_masks(void)
{
  isa8888_vdma s;
  isa8888_vdma_reset(&s);
  out(&s, 0x0E, 0);                 /* clear all, 8-bit */
  CHECK(isa8888_vdma_in(&s, 0x0F) == 0 && s.ch[3].masked == 0);
  out(&s, 0x0F, 0x0A);              /* ch1 and ch3 masked */
  CHECK(s.ch[0].masked == 0 && s.ch[1].masked == 1 && s.ch[2].masked == 0 && s.ch[3].masked == 1);
  out(&s, 0xDC, 0);                 /* clear all, 16-bit: cascade bit kept */
  CHECK(s.ch[5].masked == 0 && s.ch[7].masked == 0);
  CHECK(isa8888_vdma_in(&s, 0xDE) == 0x00);
  out(&s, 0xDE, 0x0A);              /* ch5 and ch7 masked */
  CHECK(s.ch[5].masked == 1 && s.ch[6].masked == 0 && s.ch[7].masked == 1);
  CHECK(isa8888_vdma_in(&s, 0xDE) == 0x0A);
}

static void test_master_clear_and_ports(void)
{
  isa8888_vdma s;
  isa8888_vdma_request r;
  isa8888_vdma_reset(&s);
  out(&s, 0x0A, 0x01);
  out(&s, 0x81, 0x09);
  CHECK(isa8888_vdma_out(&s, 0x0D, 0) == ISA8888_VDMA_RESET);
  CHECK(s.ch[1].masked == 1 && s.ch[2].page == 0);
  out(&s, 0x0A, 0x01);
  CHECK(isa8888_vdma_out(&s, 0xDA, 0) == ISA8888_VDMA_RESET);
  CHECK(s.ch[1].masked == 1);       /* DAh resets both controllers */
  CHECK(isa8888_vdma_out(&s, 0x10, 0) == ISA8888_VDMA_BAD_PORT);
  CHECK(isa8888_vdma_out(&s, 0xE0, 0) == ISA8888_VDMA_BAD_PORT);
  CHECK(isa8888_vdma_out(&s, 0x80, 0) == ISA8888_VDMA_BAD_PORT); /* POST code port, not a page */
  CHECK(isa8888_vdma_in(&s, 0x10) == 0xFF);
  s.status0 = 0x12;
  CHECK(isa8888_vdma_in(&s, 0x08) == 0x12);
  CHECK(isa8888_vdma_in(&s, 0x08) == 0x00); /* read clears */
  CHECK(isa8888_vdma_request_for(&s, 4, &r) == -1);
  CHECK(isa8888_vdma_request_for(&s, 8, &r) == -1);
  CHECK(isa8888_vdma_byte_count(&s, 9) == 0);
  CHECK(isa8888_vdma_direction(&s, 9) == ISA8888_DMA_DIR_VERIFY);
}

/* Count FFFFh is a full 64 KB (128 KB on the 16-bit channels): no overflow
   in 16 bits. */
static void test_full_count(void)
{
  isa8888_vdma s;
  isa8888_vdma_reset(&s);
  out(&s, 0x0C, 0);
  out(&s, 0x01, 0xFF);
  out(&s, 0x01, 0xFF);
  CHECK(isa8888_vdma_byte_count(&s, 0) == 0x10000ul);
  out(&s, 0xD8, 0);
  out(&s, 0xCA, 0xFF);
  out(&s, 0xCA, 0xFF);
  CHECK(isa8888_vdma_byte_count(&s, 6) == 0x20000ul);
}

int main(void)
{
  test_reset();
  test_sb_channel1();
  test_16bit_channel5();
  test_channel7_and_6();
  test_flipflop();
  test_masks();
  test_master_clear_and_ports();
  test_full_count();
  if (failures) {
    printf("vdma8237: %d failed\n", failures);
    return 1;
  }
  printf("vdma8237: all passed\n");
  return 0;
}
