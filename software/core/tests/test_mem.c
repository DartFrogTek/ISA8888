/* SPDX-License-Identifier: MIT */
/* Memory on the ISA bus (cards/isa8888_mem.c) on a simulated card: a 32 KB
   BIOS at C0000h, 128 KB of video RAM at A0000h, 16 KB of RAM at D0000h. */
#include <stdio.h>
#include <string.h>
#include "../cards/isa8888_mem.h"
#include "../include/isa8888/it8888_cfg.h"
#include "../include/isa8888/pci_path.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

typedef struct card {
  uint8_t m[0x100000];
  uint32_t cfg70, bridge20, host;  /* the windows on the way, and where the driver was told the block is */
  int stuck_bit;                   /* data bit 3 of D1000h-D1FFFh always 1 */
  int no_a12;                      /* address line A12 missing on D0000h-D3FFFh */
  long calls, fail_at;
} card;
static card c;

static int at_card(uint32_t *a)
{
  uint32_t b, l, host = c.host + *a;
  if (!isa8888_path_passes_mem(6, c.bridge20, host, host) || !isa8888_cfg_mem_window(c.cfg70, &b, &l) ||
      host < b || host > l)
    return 0;
  *a = host & 0x00FFFFFFul;        /* what the IT8888 puts on the ISA bus */
  if (*a >= 0xD0000 && *a < 0xD4000 && c.no_a12)
    *a &= ~0x1000ul;
  return (*a >= 0xA0000 && *a < 0xC8000) || (*a >= 0xD0000 && *a < 0xD4000);
}
static int rd(void *x, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  uint32_t i, p;
  (void)x; (void)w;
  if (++c.calls == c.fail_at) return -1;
  for (i = 0; i < n; ++i) {
    p = a + i;
    d[i] = at_card(&p) ? c.m[p] : 0xFF;
    if (c.stuck_bit && p >= 0xD1000 && p < 0xD2000) d[i] |= 8;
  }
  return 0;
}
static int wr(void *x, uint32_t a, unsigned w, const uint8_t *d, uint32_t n)
{
  uint32_t i, p;
  (void)x; (void)w;
  if (++c.calls == c.fail_at) return -1;
  for (i = 0; i < n; ++i) {
    p = a + i;
    if (at_card(&p) && !(p >= 0xC0000 && p < 0xC8000)) c.m[p] = d[i];
  }
  return 0;
}

static void setup(isa8888_backend *be)
{
  uint32_t i;
  uint8_t s = 0;
  memset(&c, 0, sizeof(c));
  memset(be, 0, sizeof(*be));
  be->mem_read = rd;
  be->mem_write = wr;
  c.host = 0xD0000000ul;
  c.cfg70 = isa8888_cfg_mem_decode(c.host, 20, ISA8888_POS_MEM_SPEED_SLOW);
  c.bridge20 = isa8888_cfg_bridge_memwin(c.host, c.host + ISA8888_MEM_BLOCK - 1ul);
  for (i = 0; i < 0x8000; ++i) c.m[0xC0000 + i] = (uint8_t)(i * 7u + (i >> 8));
  c.m[0xC0000] = 0x55; c.m[0xC0001] = 0xAA; c.m[0xC0002] = 64;
  for (i = 0; i < 0x7FFF; ++i) s = (uint8_t)(s + c.m[0xC0000 + i]);
  c.m[0xC7FFF] = (uint8_t)(0u - s);
}

static void test_scan(void)
{
  isa8888_backend be;
  isa8888_mem_area a[8];
  int n;
  setup(&be);
  n = isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 8);
  CHECK(n == 5);
  CHECK(a[0].kind == ISA8888_MEM_DATA && a[0].first == 0xA0000 && a[0].last == 0xBFFFF);
  CHECK(a[1].kind == ISA8888_MEM_ROM && a[1].first == 0xC0000 && a[1].last == 0xC7FFF);
  CHECK(a[1].rom_bytes == 32768 && a[1].rom_sum_ok);
  CHECK(a[2].kind == ISA8888_MEM_EMPTY && a[2].first == 0xC8000 && a[2].last == 0xCFFFF);
  CHECK(a[3].kind == ISA8888_MEM_DATA && a[3].first == 0xD0000 && a[3].last == 0xD3FFF);
  CHECK(a[4].kind == ISA8888_MEM_EMPTY && a[4].last == 0xFFFFF);
  c.m[0xC1234] ^= 1;
  CHECK(isa8888_mem_scan(&be, 0xC0000, 0xC7FFF, a, 8) == 1 && a[0].kind == ISA8888_MEM_ROM && !a[0].rom_sum_ok);
  /* a BIOS longer than what is scanned is no BIOS here */
  CHECK(isa8888_mem_scan(&be, 0xC0000, 0xC3FFF, a, 8) == 1 && a[0].kind == ISA8888_MEM_DATA);
  /* too few entries: the last one takes the rest */
  CHECK(isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 2) == 2 && a[1].last == 0xFFFFF);
  CHECK(isa8888_mem_scan(&be, 0xA0100, 0xFFFFF, a, 8) == -1);
  c.fail_at = c.calls + 3;
  CHECK(isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 8) == -1);
  /* a closed window anywhere on the way: nothing answers */
  setup(&be); c.bridge20 = isa8888_cfg_bridge_memwin(0xE0000000ul, 0xE00FFFFFul);
  CHECK(isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 8) == 1 && a[0].kind == ISA8888_MEM_EMPTY);
  setup(&be); c.cfg70 = 0;
  CHECK(isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 8) == 1 && a[0].kind == ISA8888_MEM_EMPTY);
  be.mem_read = NULL;
  CHECK(isa8888_mem_scan(&be, 0xA0000, 0xFFFFF, a, 8) == -1);
}

static void test_ram(void)
{
  static uint8_t before[0x100000], save[0x4000];
  isa8888_backend be;
  isa8888_mem_test t;
  unsigned w;
  setup(&be);
  memset(c.m + 0xD0000, 0x37, 0x4000);
  memcpy(before, c.m, sizeof(before));
  for (w = 1; w <= 4; w *= 2) {
    CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x4000, w, save, &t) == 0);
    CHECK(t.tested == 0x4000 && t.bad == 0 && t.restored && !memcmp(before, c.m, sizeof(before)));
  }
  CHECK(isa8888_mem_ram_test(&be, 0xC0000, 0x800, 1, save, &t) == 1 && t.bad);       /* a ROM */
  CHECK(!memcmp(before, c.m, sizeof(before)));
  CHECK(isa8888_mem_ram_test(&be, 0xE0000, 0x800, 1, save, &t) == 1 && t.read == 0xFF);  /* nothing there */
  c.stuck_bit = 1;
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x4000, 1, save, &t) == 1 && t.first_bad >= 0xD1000 && t.first_bad < 0xD2000);
  c.stuck_bit = 0;
  c.no_a12 = 1;   /* D0000h and D1000h are the same byte: only seen over 4 KB */
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x800, 1, save, &t) == 0);
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x2000, 1, save, &t) == 1 && t.bad);
  c.no_a12 = 0;
  c.fail_at = c.calls + 2;
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x400, 1, save, &t) == -1 && !t.restored);
  CHECK(isa8888_mem_ram_test(&be, 0xD0001, 0x400, 2, save, &t) == -1);
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x401, 2, save, &t) == -1);
  CHECK(isa8888_mem_ram_test(&be, 0xD0000, 0x400, 3, save, &t) == -1);
}

int main(void)
{
  test_scan();
  test_ram();
  printf(fails ? "mem: %d FAILED\n" : "mem: all passed\n", fails);
  return fails ? 1 : 0;
}
