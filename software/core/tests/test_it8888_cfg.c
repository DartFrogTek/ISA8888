/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/it8888_cfg: default init, command bits, DDMA bases,
   positive decode words, bridge I/O windows. */
#include <stdio.h>
#include "../include/isa8888/it8888_cfg.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_init(void)
{
  isa8888_cfg_write w[ISA8888_CFG_DEFAULT_COUNT];
  uint16_t c = 0x1234;
  uint8_t ch;
  printf("default init and command bits\n");
  CHECK(isa8888_cfg_default_init(w) == 6);
  CHECK(w[0].offset == 0x40 && w[0].width == 4 && w[0].value == 0x83918381ul);
  CHECK(w[2].offset == 0x48 && w[2].value == 0x83D30000ul);
  CHECK(w[4].offset == 0x50 && w[4].value == 0x01FFF023ul);
  CHECK(w[5].offset == 0x54 && w[5].value == 0x8C003F3Ful);
  CHECK(isa8888_cfg_command_enable(0x0400, &c) == 1 && c == 0x0407);
  c = 0x1234;
  CHECK(isa8888_cfg_command_enable(0xFFFF, &c) == 0 && c == 0x1234);
  /* the bases the default init gives */
  CHECK(isa8888_cfg_ddma_base(w[0].value, 0) == 0x8380 && isa8888_cfg_ddma_base(w[0].value, 1) == 0x8390);
  CHECK(isa8888_cfg_ddma_base(w[1].value, 2) == 0x83A0 && isa8888_cfg_ddma_base(w[1].value, 3) == 0x83B0);
  CHECK(isa8888_cfg_ddma_base(w[2].value, 4) == 0 && isa8888_cfg_ddma_base(w[2].value, 5) == 0x83D0);
  CHECK(isa8888_cfg_ddma_base(w[3].value, 6) == 0x83E0 && isa8888_cfg_ddma_base(w[3].value, 7) == 0x83F0);
  for (ch = 0; ch < 8; ++ch)
    CHECK(isa8888_cfg_ddma_reg(ch) == 0x40 + 4 * (ch / 2));
}

static void test_decode(void)
{
  printf("positive decode words\n");
  CHECK(isa8888_cfg_pos_decode(0x8340, 3, ISA8888_POS_IO_SPEED_FAST, 0) == 0xE3008340ul);
  CHECK(isa8888_cfg_pos_decode(0x8240, 4, ISA8888_POS_IO_SPEED_FAST, 0) == 0xE4008240ul);
  CHECK(isa8888_cfg_pos_decode(0x8220, 4, ISA8888_POS_IO_SPEED_FAST, 0) == 0xE4008220ul);
  CHECK(isa8888_cfg_pos_decode(0x03F0, 3, ISA8888_POS_IO_SPEED_FAST, 1) == 0xF30003F0ul);
  CHECK(isa8888_cfg_pos_matches(0xE3008340ul, 0x8340, 3) && isa8888_cfg_pos_matches(0xA3008340ul, 0x8340, 3));
  CHECK(isa8888_cfg_pos_matches(0xC4008220ul, 0x8220, 4) && !isa8888_cfg_pos_matches(0x84008220ul, 0x8220, 4));
  CHECK(!isa8888_cfg_pos_matches(0x63008340ul, 0x8340, 3) && !isa8888_cfg_pos_matches(0xE4008340ul, 0x8340, 3));
  /* one window for several cards: 300h-37Fh, and 380h-3FFh at 8780h */
  CHECK(isa8888_cfg_pos_decode(0x8200, 8, ISA8888_POS_IO_SPEED_FAST, 0) == 0);   /* 128 ports at most */
  CHECK(isa8888_cfg_pos_decode(0x8300, 7, ISA8888_POS_IO_SPEED_FAST, 0) == 0xE7008300ul);
  CHECK(isa8888_cfg_pos_covers(0xE7008300ul, 0x8300, 32) && isa8888_cfg_pos_covers(0xA7008300ul, 0x8340, 8));
  CHECK(!isa8888_cfg_pos_covers(0xE7008300ul, 0x8380, 1) && !isa8888_cfg_pos_covers(0xE7008300ul, 0x8378, 16));
  CHECK(isa8888_cfg_pos_covers(0xA7008780ul, 0x87F0, 8) && isa8888_cfg_pos_covers(0xA7008780ul, 0x87B0, 0x30));
  CHECK(isa8888_cfg_pos_covers(0xE30087F0ul, 0x87F0, 8) && !isa8888_cfg_pos_covers(0xE30087F0ul, 0x87F0, 9));
  CHECK(!isa8888_cfg_pos_covers(0x670087F0ul, 0x87F0, 8) && !isa8888_cfg_pos_covers(0x87008780ul, 0x87F0, 8) &&
        !isa8888_cfg_pos_covers(0xF7008780ul, 0x87F0, 8) && !isa8888_cfg_pos_covers(0xFFFFFFFFul, 0xFFF0, 8));
  CHECK(!isa8888_cfg_pos_matches(0xF3008340ul, 0x8340, 3) && !isa8888_cfg_pos_matches(0xE3008348ul, 0x8340, 3));
}

static void test_iowin(void)
{
  isa8888_iowin w;
  printf("bridge I/O windows\n");
  CHECK(isa8888_cfg_iowin_valid(0x8000, 0x8FFF));
  CHECK(!isa8888_cfg_iowin_valid(0x8100, 0x8FFF) && !isa8888_cfg_iowin_valid(0x8000, 0x8FFE));
  CHECK(!isa8888_cfg_iowin_valid(0x9000, 0x8FFF) && !isa8888_cfg_iowin_valid(0x10000ul, 0x10FFFul));
  CHECK(isa8888_cfg_bridge_iowin(&w, 0x8000, 0x7FFF, 0, ISA8888_IOWIN_ORDER_SAFE) == 0);
  CHECK(isa8888_cfg_bridge_iowin(&w, 0x8000, 0x8FFF, 0x0404, ISA8888_IOWIN_ORDER_SAFE) == 1);
  CHECK(w.io_base == 0x80 && w.io_limit == 0x80 && w.io_base_upper == 0 && w.io_limit_upper == 0 && w.new_command == 0x0405);
  CHECK(w.count == 6 && w.w[0].offset == 0x04 && w.w[0].value == 0x0404 && w.w[1].offset == 0x30 &&
        w.w[2].offset == 0x32 && w.w[3].offset == 0x1C && w.w[3].width == 1 && w.w[4].offset == 0x1D &&
        w.w[5].offset == 0x04 && w.w[5].value == 0x0405);
  CHECK(isa8888_cfg_bridge_iowin(&w, 0x8000, 0x8FFF, 0x0007, ISA8888_IOWIN_ORDER_SAFE) == 1 && w.w[0].value == 0x0006);
  CHECK(isa8888_cfg_bridge_iowin(&w, 0x1000, 0xFFFF, 0x0006, ISA8888_IOWIN_ORDER_DIRECT) == 1);
  CHECK(w.count == 5 && w.w[0].offset == 0x04 && w.w[0].value == 0x0007 && w.w[1].offset == 0x1C && w.w[1].value == 0x10 &&
        w.w[2].offset == 0x1D && w.w[2].value == 0xF0 && w.w[3].offset == 0x30 && w.w[4].offset == 0x32);
}

static void test_alias(void)
{
  isa8888_cfg_write w[ISA8888_CFG_DEFAULT_COUNT];
  printf("default init at another alias\n");
  CHECK(isa8888_cfg_default_init_at(w, 0xA000) == ISA8888_CFG_DEFAULT_COUNT);
  CHECK(w[0].value == 0xA391A381ul && w[1].value == 0xA3B1A3A1ul && w[2].value == 0xA3D30000ul &&
        w[3].value == 0xA3F3A3E3ul && w[4].value == 0x01FFF023ul && w[5].value == 0x8C003F3Ful);
  CHECK(isa8888_cfg_default_init_at(w, 0x8000) == ISA8888_CFG_DEFAULT_COUNT && w[0].value == 0x83918381ul);
  CHECK(isa8888_cfg_default_init_at(w, 0x8100) == ISA8888_CFG_DEFAULT_COUNT && w[0].value == 0x83918381ul);
}

static void test_mem(void)
{
  uint32_t b = 1, l = 1;
  /* 1 MB at D0000000h, slow: the block mem-open uses */
  CHECK(isa8888_cfg_mem_decode(0xD0000000ul, 20, 1) == 0xA6D00000ul);
  CHECK(isa8888_cfg_mem_window(0xA6D00000ul, &b, &l) && b == 0xD0000000ul && l == 0xD00FFFFFul);
  /* data sheet 6.3.18: 16 KB at 0C8000h, 128 KB at 0A0000h, 2 MB */
  CHECK(isa8888_cfg_mem_decode(0x000C8000ul, 14, 0) == 0x80000C80ul);
  CHECK(isa8888_cfg_mem_decode(0x000A0000ul, 17, 3) == 0xE3000A00ul);
  CHECK(isa8888_cfg_mem_window(0xE3000A00ul, &b, &l) && b == 0xA0000ul && l == 0xBFFFFul);
  CHECK(isa8888_cfg_mem_decode(0x12E00000ul, 21, 2) == 0xC712E000ul);
  CHECK(isa8888_cfg_mem_window(0xC712E000ul, &b, &l) && b == 0x12E00000ul && l == 0x12FFFFFFul);
  CHECK(isa8888_cfg_mem_decode(0x000A4000ul, 17, 1) == 0);   /* not a multiple of the size */
  CHECK(isa8888_cfg_mem_decode(0xD0000000ul, 13, 1) == 0 && isa8888_cfg_mem_decode(0xD0000000ul, 22, 1) == 0);
  CHECK(!isa8888_cfg_mem_window(0x26D00000ul, &b, &l) && !isa8888_cfg_mem_window(0xFFFFFFFFul, &b, &l));
  CHECK(isa8888_cfg_mem_host_valid(0xD0000000ul) && isa8888_cfg_mem_host_valid(0xD1000000ul));
  CHECK(!isa8888_cfg_mem_host_valid(0) && !isa8888_cfg_mem_host_valid(0xD0100000ul));
  CHECK(isa8888_cfg_bridge_memwin(0xD0000000ul, 0xD00FFFFFul) == 0xD000D000ul);
  CHECK(isa8888_cfg_bridge_memwin(0xD1000000ul, 0xD23FFFFFul) == 0xD230D100ul);
  CHECK(isa8888_cfg_memwin_valid(0xD0000000ul, 0xD00FFFFFul) && !isa8888_cfg_memwin_valid(0xD0000000ul, 0xD007FFFFul) &&
        !isa8888_cfg_memwin_valid(0xD0080000ul, 0xD00FFFFFul) && !isa8888_cfg_memwin_valid(0, 0xFFFFFul) &&
        !isa8888_cfg_memwin_valid(0xD0100000ul, 0xD00FFFFFul));
  /* below 1 MB, for 8-bit cards: the smallest window that covers the part */
  CHECK(isa8888_cfg_mem_low_decode(0xD4000, 0xDFFFF, 1) == 0xA2000D00ul);
  CHECK(isa8888_cfg_mem_low_decode(0xD0000, 0xDFFFF, 2) == 0xC2000D00ul);   /* the Ortec card's own setup */
  CHECK(isa8888_cfg_mem_low_decode(0xD8000, 0xDFFFF, 1) == 0xA1000D80ul);
  CHECK(isa8888_cfg_mem_low_decode(0xC8000, 0xCBFFF, 1) == 0xA0000C80ul);
  CHECK(isa8888_cfg_mem_low_decode(0xCC000, 0xD3FFF, 1) == 0xA3000C00ul);
  CHECK(isa8888_cfg_mem_low_valid(0xC0000, 0xDFFFF) && !isa8888_cfg_mem_low_valid(0xBC000, 0xC3FFF) &&
        !isa8888_cfg_mem_low_valid(0xDC000, 0xE3FFF) && !isa8888_cfg_mem_low_valid(0xD2000, 0xD7FFF) &&
        !isa8888_cfg_mem_low_valid(0xD4000, 0xD6FFF) && !isa8888_cfg_mem_low_valid(0xD8000, 0xD4000) &&
        !isa8888_cfg_mem_low_valid(0xD4000, 0xFFFFFFFFul) && isa8888_cfg_mem_low_decode(0xD2000, 0xD7FFF, 1) == 0);
  CHECK(isa8888_cfg_bridge_memwin(0, 0xFFFFFul) == 0);
}

int main(void)
{
  test_init();
  test_alias();
  test_decode();
  test_iowin();
  test_mem();
  if (fails) { printf("it8888_cfg: %d failed\n", fails); return 1; }
  printf("it8888_cfg: all passed\n");
  return 0;
}
