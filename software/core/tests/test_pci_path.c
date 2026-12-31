/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/pci_path: the walk to the IT8888 on two machines
   (the Q87 with an ASM1083 card, the reference machine with an IT8893),
   bridge names, subtractive decode, the bridge-open plan, alias choice and
   slow decode. */
#include <stdio.h>
#include <string.h>
#include "../include/isa8888/pci_path.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct fdev {
  uint8_t b, d, f;
  uint32_t cfg[64];
} fdev;

typedef struct ftopo {
  fdev dev[16];
  unsigned n, reads, reads_bus[256];
} ftopo;

static fdev *add(ftopo *t, uint8_t b, uint8_t d, uint8_t f, uint32_t id, uint32_t cls, int bridge, uint8_t sec, uint8_t sub)
{
  fdev *x = &t->dev[t->n++];
  memset(x, 0, sizeof(*x));
  x->b = b; x->d = d; x->f = f;
  x->cfg[0] = id;
  x->cfg[2] = cls;
  x->cfg[3] = bridge ? 0x00010000ul : 0;
  if (bridge) x->cfg[6] = ((uint32_t)sub << 16) | ((uint32_t)sec << 8) | b;
  return x;
}

static void pcie(fdev *x, unsigned type)
{
  x->cfg[1] |= 0x00100000ul;   /* capability list */
  x->cfg[0x34 / 4] = 0x50;
  x->cfg[0x50 / 4] = 0x00006001ul;   /* PM cap, next 60h */
  x->cfg[0x60 / 4] = 0x00020010ul | ((uint32_t)type << 20);
}

static int frd(void *ctx, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v)
{
  ftopo *t = (ftopo *)ctx;
  unsigned i;
  t->reads++;
  t->reads_bus[b]++;
  for (i = 0; i < t->n; ++i)
    if (t->dev[i].b == b && t->dev[i].d == d && t->dev[i].f == f) { *v = t->dev[i].cfg[off / 4]; return 1; }
  *v = 0xFFFFFFFFul;
  return 1;
}

/* Q87: host 0:0.0, root port 0:1C.4 -> bus 4: ASM1083 4:0.0 -> bus 5: IT8888 5:1.0 (instance ...0800) */
static void q87(ftopo *t)
{
  fdev *x;
  memset(t, 0, sizeof(*t));
  add(t, 0, 0, 0, 0x0C008086ul, 0x06000000ul, 0, 0, 0);
  add(t, 0, 0x14, 0, 0x8C318086ul, 0x0C033000ul, 0, 0, 0);
  x = add(t, 0, 0x1C, 0, 0x8C108086ul, 0x060400D5ul, 1, 1, 1); pcie(x, 4);
  x = add(t, 0, 0x1C, 4, 0x8C188086ul, 0x060400D5ul, 1, 4, 5); pcie(x, 4);
  t->dev[2].cfg[3] |= 0x00800000ul;   /* 0:1C is multi-function */
  x = add(t, 4, 0, 0, ISA8888_ASM108X_ID, 0x06040001ul, 1, 5, 5); pcie(x, 7);
  add(t, 5, 1, 0, 0x88881283ul, 0x06800001ul, 0, 0, 0);
}

static void test_walk(void)
{
  ftopo t;
  isa8888_pci_node nd[ISA8888_PATH_MAX], par;
  unsigned n = 99;
  printf("walk: Q87 + ASM1083\n");
  q87(&t);
  CHECK(isa8888_path_walk(frd, &t, 0, 5, nd, ISA8888_PATH_MAX, &n) == 1);
  CHECK(n == 2);
  CHECK(nd[0].bus == 0 && nd[0].dev == 0x1C && nd[0].fn == 4 && nd[0].pcie == 4 && nd[0].secondary == 4);
  CHECK(nd[1].bus == 4 && nd[1].dev == 0 && nd[1].vendor == 0x1B21 && nd[1].device == 0x1080 && nd[1].pcie == 7);
  CHECK(t.reads_bus[5] == 0);   /* never probes the IT8888's own bus */
  CHECK(strcmp(isa8888_path_name(&nd[1]), "ASMedia ASM1083/1085 PCIe-to-PCI bridge") == 0);
  CHECK(strcmp(isa8888_path_name(&nd[0]), "PCIe root port") == 0);
  CHECK(isa8888_path_walk(frd, &t, 0, 0, nd, ISA8888_PATH_MAX, &n) == 1 && n == 0);
  CHECK(isa8888_path_walk(frd, &t, 0, 9, nd, ISA8888_PATH_MAX, &n) == 0);
  t.reads_bus[5] = 0;
  CHECK(isa8888_path_find_parent(frd, &t, 5, 4, &par) == 1);
  CHECK(par.bus == 4 && par.dev == 0 && par.fn == 0 && isa8888_path_is_asm108x(par.vendor, par.device));
  CHECK(t.reads_bus[5] == 0);
  CHECK(isa8888_path_find_parent(frd, &t, 4, 3, &par) == 1 && par.dev == 0x1C && par.fn == 4);
  CHECK(isa8888_path_find_parent(frd, &t, 5, 3, &par) == 0);   /* the ASM1083 is on bus 4 */
  CHECK(isa8888_path_find_parent(frd, &t, 0, 255, &par) == 0);
}

/* the reference machine: root port 0:1C.3 -> IT8893 3:0.0 (subtractive) -> IT8888 4:8.0 */
static void test_it8893(void)
{
  ftopo t;
  fdev *x;
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  unsigned n = 0;
  isa8888_bridge_plan p;
  printf("walk: IT8893 (subtractive)\n");
  memset(&t, 0, sizeof(t));
  add(&t, 0, 0, 0, 0x01508086ul, 0x06000000ul, 0, 0, 0);
  x = add(&t, 0, 0x1C, 0, 0x1E108086ul, 0x060400C4ul, 1, 1, 1); pcie(x, 4);
  x->cfg[3] |= 0x00800000ul;
  x = add(&t, 0, 0x1C, 3, 0x1E168086ul, 0x060400C4ul, 1, 3, 4); pcie(x, 4);
  add(&t, 3, 0, 0, 0x88931283ul, 0x06040141ul, 1, 4, 4);   /* no PCIe cap visible, prog-if 01 */
  add(&t, 4, 8, 0, 0x88881283ul, 0x06800001ul, 0, 0, 0);
  CHECK(isa8888_path_walk(frd, &t, 0, 4, nd, ISA8888_PATH_MAX, &n) == 1 && n == 2);
  CHECK(nd[1].vendor == 0x1283 && nd[1].device == 0x8893 && nd[1].pcie == ISA8888_PCIE_NONE && nd[1].progif == 1);
  CHECK(strcmp(isa8888_path_name(&nd[1]), "ITE IT8893 PCIe-to-PCI bridge") == 0);
  CHECK(isa8888_path_subtractive(&nd[1], 0));
  /* subtractive with I/O and master on, ISA Enable off: nothing to write */
  isa8888_path_bridge_plan(&nd[1], 0x00100007ul, 0x000000F0ul, 0, 0x00000000ul, 0, 0x8000, 0x8FFF, &p);
  CHECK(p.flags == 0 && p.subtractive && !p.window_open);
}

static void test_plan(void)
{
  isa8888_pci_node asmb;
  isa8888_bridge_plan p;
  uint32_t b, l;
  printf("bridge-open plan and windows\n");
  memset(&asmb, 0, sizeof(asmb));
  asmb.vendor = 0x1B21; asmb.device = 0x1080; asmb.progif = 0;
  CHECK(!isa8888_path_subtractive(&asmb, 0x00) && isa8888_path_subtractive(&asmb, 0x40));
  /* closed window (1C = F0 base, 00 limit), command 0006, ISA Enable on with the RW1C bit set */
  isa8888_path_bridge_plan(&asmb, 0x00100006ul, 0x000000F0ul, 0, 0x04040000ul, 0x00, 0x8000, 0x8FFF, &p);
  CHECK(p.flags == (ISA8888_PLAN_OPEN_WINDOW | ISA8888_PLAN_BRIDGE_CONTROL));   /* the window write turns I/O on; master was on */
  CHECK(p.command == 0x0007 && p.bridge_control == 0x0000 && !p.window_open && !p.covers);
  /* already open over 8000-8FFF, I/O off */
  isa8888_path_bridge_plan(&asmb, 0x00000004ul, 0x00008080ul, 0, 0, 0x00, 0x8000, 0x8FFF, &p);
  CHECK(p.flags == ISA8888_PLAN_COMMAND && p.command == 0x0005 && p.covers);
  /* already right: no write (a second bridge-open in one boot must be a no-op) */
  isa8888_path_bridge_plan(&asmb, 0x00000007ul, 0x0000F010ul, 0, 0, 0x00, 0x8000, 0x8FFF, &p);
  CHECK(p.flags == 0 && p.covers && p.win_base == 0x1000 && p.win_limit == 0xFFFF);
  /* 32-bit I/O window: 1C = 01/01, 30h upper base 0001, upper limit 0001 -> 10000-10FFF */
  CHECK(isa8888_path_io_window(0x00000101ul, 0x00010001ul, &b, &l) == 1 && b == 0x10000ul && l == 0x10FFFul);
  CHECK(isa8888_path_io_window(0x000000F0ul, 0, &b, &l) == 0);
}

static void test_alias(void)
{
  uint32_t rb[3], re[3];
  printf("alias block and root ranges\n");
  rb[0] = 0x0000; re[0] = 0x0CF7; rb[1] = 0x0D00; re[1] = 0xFFFF;
  CHECK(isa8888_path_pick_alias(rb, re, 2) == 0x8000);
  CHECK(isa8888_path_ranges_hold(rb, re, 2, 0x8000, 0x8FFF) && !isa8888_path_ranges_hold(rb, re, 2, 0x0C00, 0x0D10));
  /* DL380-style second root: 7000-7FFF and A000-AFFF */
  rb[0] = 0x7000; re[0] = 0x7FFF; rb[1] = 0xA000; re[1] = 0xAFFF;
  CHECK(isa8888_path_pick_alias(rb, re, 2) == 0x7000);
  rb[0] = 0x0D00; re[0] = 0x1FFF;
  CHECK(isa8888_path_pick_alias(rb, re, 1) == 0x1000);
  rb[0] = 0x0D00; re[0] = 0x17FF;
  CHECK(isa8888_path_pick_alias(rb, re, 1) == 0);
  CHECK(isa8888_path_pick_alias(rb, re, 0) == 0);
}

/* two cards: an ASM1083 on 0:1C.1 (buses 2-3), an IT8893 on 0:1C.3 (4-5) */
static void test_two_cards(void)
{
  ftopo t;
  fdev *x;
  isa8888_pci_node par;
  uint32_t rb[2], re[2], used[2];
  printf("two cards\n");
  memset(&t, 0, sizeof(t));
  x = add(&t, 0, 0x1C, 0, 0x8C108086ul, 0x060400D5ul, 1, 1, 1); pcie(x, 4);
  x->cfg[3] |= 0x00800000ul;
  x = add(&t, 0, 0x1C, 1, 0x8C128086ul, 0x060400D5ul, 1, 2, 3); pcie(x, 4);
  x = add(&t, 0, 0x1C, 3, 0x8C168086ul, 0x060400D5ul, 1, 4, 5); pcie(x, 4);
  add(&t, 2, 0, 0, ISA8888_ASM108X_ID, 0x06040001ul, 1, 3, 3);
  add(&t, 3, 0, 0, 0x88881283ul, 0x06800001ul, 0, 0, 0);
  add(&t, 4, 0, 0, 0x88931283ul, 0x06040141ul, 1, 5, 5);
  add(&t, 5, 0, 0, 0x88881283ul, 0x06800001ul, 0, 0, 0);
  CHECK(isa8888_path_find_parent(frd, &t, 5, 4, &par) == 1 && par.bus == 4 && par.device == 0x8893);
  CHECK(t.reads_bus[2] == 0 && t.reads_bus[3] == 0 && t.reads_bus[5] == 0);   /* the other card's buses are left alone */
  CHECK(isa8888_path_find_parent(frd, &t, 3, 2, &par) == 1 && par.bus == 2 && par.device == 0x1080);
  CHECK(t.reads_bus[3] == 0);

  rb[0] = 0x0000; re[0] = 0x0CF7; rb[1] = 0x0D00; re[1] = 0xFFFF;
  used[0] = 0x8000; used[1] = 0x9000;
  CHECK(isa8888_path_free_alias(rb, re, 2, used, 0, 0) == 0x8000);
  CHECK(isa8888_path_free_alias(rb, re, 2, used, 1, 0) == 0x9000);
  CHECK(isa8888_path_free_alias(rb, re, 2, used, 2, 0) == 0xA000);
  CHECK(isa8888_path_free_alias(rb, re, 2, used, 1, 0xC000) == 0xC000);
  CHECK(isa8888_path_free_alias(rb, re, 2, used, 1, 0x8000) == 0x9000);   /* wanted, but taken */
  CHECK(isa8888_path_free_alias(NULL, NULL, 0, used, 1, 0) == 0x9000);     /* ranges unknown */
  rb[0] = 0x7000; re[0] = 0x8FFF;
  CHECK(isa8888_path_free_alias(rb, re, 1, used, 1, 0x9000) == 0x7000);
  rb[0] = 0x8000; re[0] = 0x8FFF;
  CHECK(isa8888_path_free_alias(rb, re, 1, used, 1, 0) == 0);
}

static void test_slow(void)
{
  int ch = -1;
  printf("slow decode (ASM1083)\n");
  CHECK(isa8888_path_slow_decode(0x60, 4, 0xE30087F0ul, &ch) == 0xA30087F0ul && ch == 1);
  CHECK(isa8888_path_slow_decode(0x58, 4, 0xE20085D0ul, &ch) == 0xA20085D0ul && ch == 1);
  CHECK(isa8888_path_slow_decode(0x5C, 4, 0xA4008240ul, &ch) == 0xA4008240ul && ch == 0);   /* already slow */
  CHECK(isa8888_path_slow_decode(0x60, 4, 0x630087F0ul, &ch) == 0x630087F0ul && ch == 0);   /* disabled */
  CHECK(isa8888_path_slow_decode(0x63, 1, 0xE3u, &ch) == 0xA3u && ch == 1);
  CHECK(isa8888_path_slow_decode(0x62, 2, 0xE300u, &ch) == 0xA300u && ch == 1);
  CHECK(isa8888_path_slow_decode(0x62, 1, 0xE3u, &ch) == 0xE3u && ch == 0);   /* not the speed byte */
  CHECK(isa8888_path_slow_decode(0x54, 4, 0xE0000000ul, &ch) == 0xE0000000ul && ch == 0);
  CHECK(isa8888_path_slow_decode(0x70, 4, 0xE6D00000ul, &ch) == 0xA6D00000ul && ch == 1);   /* a memory window */
  CHECK(isa8888_path_slow_decode(0x80, 4, 0xE0000000ul, NULL) == 0xE0000000ul);
}

static void test_mem(void)
{
  static const uint32_t rb[] = { 0xA0000ul, 0xCF200000ul }, re[] = { 0xBFFFFul, 0xFEAFFFFFul };
  static const uint32_t ub[] = { 0xD0000000ul, 0xE0000000ul, 0xF7C00000ul };
  static const uint32_t ue[] = { 0xD00FFFFFul, 0xEFFFFFFFul, 0xF7FFFFFFul };
  static const uint32_t all_b[] = { 0xCF200000ul }, all_e[] = { 0xF7FFFFFFul };
  uint32_t b, l;
  CHECK(isa8888_path_mem_window(0xD000D000ul, &b, &l) && b == 0xD0000000ul && l == 0xD00FFFFFul);
  CHECK(!isa8888_path_mem_window(0x0000FFF0ul, &b, &l) && !isa8888_path_mem_window(0xFFFFFFFFul, &b, &l));
  CHECK(isa8888_path_passes_mem(0x0007, 0xD000D000ul, 0xD0000000ul, 0xD00FFFFFul));
  CHECK(!isa8888_path_passes_mem(0x0005, 0xD000D000ul, 0xD0000000ul, 0xD00FFFFFul));   /* memory off */
  CHECK(!isa8888_path_passes_mem(0x0007, 0xD000D000ul, 0xD0000000ul, 0xD01FFFFFul));   /* only a part */
  CHECK(!isa8888_path_passes_mem(0xFFFFFFFFul, 0xD000D000ul, 0xD0000000ul, 0xD00FFFFFul));
  /* D0 taken, E0-EF taken: D1.  With D1-DF wanted by someone else too, F0. */
  CHECK(isa8888_path_free_mem(rb, re, 2, ub, ue, 3, 0) == 0xD1000000ul);
  CHECK(isa8888_path_free_mem(rb, re, 2, ub, ue, 3, 0xF1000000ul) == 0xF1000000ul);
  CHECK(isa8888_path_free_mem(rb, re, 2, ub, ue, 3, 0xE1000000ul) == 0xD1000000ul);   /* taken */
  CHECK(isa8888_path_free_mem(rb, re, 2, ub, ue, 3, 0xF8000000ul) == 0xD1000000ul);   /* too high */
  CHECK(isa8888_path_free_mem(rb, re, 2, ub, ue, 3, 0xD1100000ul) == 0xD1000000ul);   /* not on 16 MB */
  CHECK(isa8888_path_free_mem(rb, re, 2, all_b, all_e, 1, 0) == 0);
  CHECK(isa8888_path_free_mem(rb, re, 0, ub, ue, 3, 0) == 0);                         /* ranges unknown */
  {
    /* the M93p's root bus, 2026-12-30 */
    static const uint32_t mb[] = {0xA0000, 0xD4000, 0xD8000, 0xDC000, 0xE0000, 0xE4000, 0xDF200000ul};
    static const uint32_t me[] = {0xBFFFF, 0xD7FFF, 0xDBFFF, 0xDFFFF, 0xE3FFF, 0xE7FFF, 0xFEAFFFFFul};
    static const uint32_t xb[] = {0xD8800}, xe[] = {0xD88FF}, yb[] = {0xD0000}, ye[] = {0xDFFFF};
    uint32_t a = 1, z = 1;
    CHECK(isa8888_path_low_mem(mb, me, 7, NULL, NULL, 0, &a, &z) && a == 0xD4000 && z == 0xDFFFF);
    CHECK(isa8888_path_low_mem(mb, me, 7, xb, xe, 1, &a, &z) && a == 0xD4000 && z == 0xD7FFF);  /* the first of two equal parts */
    CHECK(!isa8888_path_low_mem(mb, me, 7, yb, ye, 1, &a, &z));
    CHECK(!isa8888_path_low_mem(mb, me, 1, NULL, NULL, 0, &a, &z));   /* only the VGA range */
    CHECK(!isa8888_path_low_mem(mb, me, 0, NULL, NULL, 0, &a, &z));
    CHECK(isa8888_path_passes_mem(6, 0, 0xD4000, 0xDFFFF) && !isa8888_path_passes_mem(6, 0x0000FFF0ul, 0xD4000, 0xDFFFF));
  }
}

int main(void)
{
  test_walk();
  test_it8893();
  test_plan();
  test_alias();
  test_two_cards();
  test_slow();
  test_mem();
  printf(fails ? "pci_path: %d FAILED\n" : "pci_path: all passed\n", fails);
  return fails ? 1 : 0;
}
