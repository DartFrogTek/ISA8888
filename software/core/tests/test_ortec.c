/* SPDX-License-Identifier: MIT */
/* isa8888_ortec.c: the card the user names, next to a PicoGFX, a PicoMEM, card
   BIOSes and Plug and Play cards.  Its numbers are from the settings of its own
   Windows XP software; the card itself has not been on this code. */
#include "../cards/isa8888_ortec.h"
#include "../include/isa8888/it8888_cfg.h"
#include "../include/isa8888/setup.h"
#include "pnp_card.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++bad; } } while (0)
/* checked by the compiler: 292h, 11h ports */
typedef char ortec_ports_ok[ISA8888_ORTEC_PORT == 0x292 && ISA8888_ORTEC_PORTS == 0x11 && ISA8888_ORTEC_PORT_LAST == 0x2A2 ? 1 : -1];

typedef struct bus {
  pnp_bus p;
  uint64_t us;
  int pgfx, picomem, rom_at;   /* rom_at: a card BIOS at this address */
  int touched;                 /* writes to 292h-2A2h */
  uint8_t count;
} bus;

static int rd(void *c, uint16_t hp, uint8_t *v)
{
  bus *b = (bus *)c;
  const uint16_t p = (uint16_t)(hp & 0x3FF);
  ++b->us;
  *v = 0xFF;
  if (b->pgfx && p == 0x2A0) *v = 0xD2;
  if (b->pgfx && p == 0x2A5) *v = 1;
  if (b->picomem && p == 0x2A3) *v = b->count++;
  (void)pnp_read(&b->p, p, v);
  return 0;
}
static int wr(void *c, uint16_t hp, uint8_t v)
{
  bus *b = (bus *)c;
  ++b->us;
  if ((hp & 0x3FF) >= ISA8888_ORTEC_PORT && (hp & 0x3FF) <= ISA8888_ORTEC_PORT_LAST) ++b->touched;
  if ((hp & 0xFFF) == 0x279) pnp_address(&b->p, v);
  if ((hp & 0xFFF) == 0xA79) pnp_data(&b->p, v);
  return 0;
}
/* the card's 64 KB hold data; a BIOS where rom_at says */
static int mr(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  bus *b = (bus *)c;
  uint32_t i;
  (void)w;
  for (i = 0; i < n; ++i, ++a) {
    d[i] = a >= 0xD0000 && a <= 0xDFFFF ? (uint8_t)(a * 3u) : 0xFF;
    if (b->rom_at && a >= (uint32_t)b->rom_at && a < (uint32_t)b->rom_at + 0x800u)
      d[i] = (uint8_t)(a == (uint32_t)b->rom_at ? 0x55 : a == (uint32_t)b->rom_at + 1u ? 0xAA : a == (uint32_t)b->rom_at + 2u ? 4 : 0);
  }
  return 0;
}
static uint64_t now(void *c) { return ((bus *)c)->us++; }

static isa8888_backend on(bus *b)
{
  isa8888_backend be;
  memset(&be, 0, sizeof(be));
  memset(b, 0, sizeof(*b));
  be.ctx = b; be.port_read = rd; be.port_write = wr; be.mem_read = mr; be.now_us = now;
  return be;
}

/* a card that can go to 280h, 2A0h, 2C0h ... in steps of 32 ports; where it went */
static uint16_t pnp_goes_to(uint32_t ortec, uint16_t first, isa8888_pnp *p)
{
  static bus b;
  static isa8888_found f;
  isa8888_backend be = on(&b);
  b.p.n = 1;
  pnp_begin(&b.p.c[0], "ABC1234", 1, "Any card"); pnp_part(&b.p.c[0], "ABC1234", NULL); pnp_io(&b.p.c[0], first, 0x2C0, 16, 16); pnp_end(&b.p.c[0]);
  pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  if (ortec) CHECK(isa8888_ortec_declare(&f, ortec) == ISA8888_ORTEC_OK);
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, p) == 0 && p->n_parts == 1 && p->part[0].state == ISA8888_PNP_SET);
  CHECK(!ortec || !b.touched);
  CHECK(pnp_at(&b.p, 0, 0, 0, 16, isa8888_setup_port(0x8000, p->part[0].io[0])) == 0);
  return p->part[0].io[0];
}

int main(void)
{
  static bus b;
  static isa8888_found f;
  static isa8888_pnp p;
  isa8888_backend be;
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint32_t first, last;
  int i, k, n, in;

  /* the numbers: 292h, 11h ports, D0000h, 10000h; and the bridge's register as its owner has it */
  CHECK(isa8888_cfg_mem_decode(0xD0000ul, ISA8888_ORTEC_MEM_LOG2, 2) == 0xC2000D00ul);
  CHECK(isa8888_cfg_mem_window(0xC2000D00ul, &first, &last) && first == 0xD0000ul && last == 0xDFFFFul);
  CHECK(isa8888_cfg_mem_window(isa8888_cfg_mem_decode(0xC0000ul, ISA8888_ORTEC_MEM_LOG2, 2), &first, &last) && first == 0xC0000ul && last == 0xCFFFFul);

  /* the setup's windows have all its ports, in one piece */
  n = isa8888_setup_windows(0x8000, 0, w);
  for (i = ISA8888_ORTEC_PORT; i <= (int)ISA8888_ORTEC_PORT_LAST; ++i) {
    const uint16_t hp = isa8888_setup_port(0x8000, (uint16_t)i);
    for (k = in = 0; k < n; ++k) in |= hp >= w[k].base && hp < w[k].base + (1u << w[k].size_log2);
    CHECK(in && hp == 0x8692 + (i - 0x292));
  }

  CHECK(isa8888_ortec_mem("d000") == 0xD0000ul && isa8888_ortec_mem("C000h") == 0xC0000ul && isa8888_ortec_mem("D0000") == 0xD0000ul);
  CHECK(!isa8888_ortec_mem("") && !isa8888_ortec_mem("d") && !isa8888_ortec_mem("d00") && !isa8888_ortec_mem("e000") && !isa8888_ortec_mem("d0000x") && !isa8888_ortec_mem("d8000"));

  /* never found by itself, with its memory there; named, it is noted and nothing is written to its ports */
  be = on(&b);
  CHECK(isa8888_find_cards(&be, 0x8000, 0, &f) == 0 && !f.ortec && !f.pgfx && !f.picomem);
  CHECK(isa8888_ortec_declare(&f, 0xE0000ul) == ISA8888_ORTEC_BAD_MEM && !f.ortec);
  CHECK(isa8888_ortec_declare(&f, 0xD0000ul) == ISA8888_ORTEC_OK && f.ortec == 0xD0000ul && !b.touched);
  CHECK(isa8888_found_channels(&f, 0x0A) == 0);

  /* the PicoGFX and the PicoMEM have some of its ports: told, never both */
  be = on(&b); b.pgfx = 1;
  CHECK(isa8888_find_cards(&be, 0x8000, 0, &f) == 0 && f.pgfx && isa8888_ortec_declare(&f, 0xD0000ul) == ISA8888_ORTEC_PORTS_TAKEN);
  be = on(&b); b.picomem = 1;
  CHECK(isa8888_find_cards(&be, 0x8000, 0, &f) == 0 && f.picomem && isa8888_ortec_declare(&f, 0xC0000ul) == ISA8888_ORTEC_PORTS_TAKEN);

  /* a BIOS inside its 64 KB, or just outside */
  for (i = 0; i < 6; ++i) {
    static const struct { uint32_t rom, mem; int r; } t[6] = {
      { 0xC0000, 0xC0000, ISA8888_ORTEC_MEM_TAKEN }, { 0xC0000, 0xD0000, ISA8888_ORTEC_OK }, { 0xCF800, 0xC0000, ISA8888_ORTEC_MEM_TAKEN },
      { 0xCF800, 0xD0000, ISA8888_ORTEC_OK }, { 0xD8000, 0xD0000, ISA8888_ORTEC_MEM_TAKEN }, { 0xE0000, 0xD0000, ISA8888_ORTEC_OK } };
    be = on(&b); b.rom_at = (int)t[i].rom;
    CHECK(isa8888_find_cards(&be, 0x8000, 0, &f) == 0 && isa8888_ortec_declare(&f, t[i].mem) == t[i].r);
  }

  /* Plug and Play: 290h and 2A0h are not given away with the card named, and are without */
  CHECK(pnp_goes_to(0, 0x290, &p) == 0x290 && isa8888_ortec_pnp_clash(&p) == -1);
  CHECK(pnp_goes_to(0, 0x2A0, &p) == 0x2A0);
  p.part[0].state = ISA8888_PNP_ON;                      /* as a second setup in that boot finds it */
  CHECK(isa8888_ortec_pnp_clash(&p) == 0);
  CHECK(pnp_goes_to(0xD0000ul, 0x290, &p) == 0x2B0);
  CHECK(pnp_goes_to(0xC0000ul, 0x2A0, &p) == 0x2B0);
  p.part[0].state = ISA8888_PNP_ON;
  CHECK(isa8888_ortec_pnp_clash(&p) == -1);
  CHECK(pnp_goes_to(0xD0000ul, 0x280, &p) == 0x280);     /* 280h-28Fh is free */

  printf("test_ortec: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
