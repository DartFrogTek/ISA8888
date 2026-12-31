/* SPDX-License-Identifier: MIT */
/* setup.c on a made-up IT8888: order of the steps, what a second run does, and
   that nothing is sent after a failure or a slow access. */
#include "../include/isa8888/setup.h"
#include "../include/isa8888/it8888_cfg.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define SMALL (ISA8888_OPEN_PGUS | ISA8888_OPEN_IDE)   /* what 58h opens */
#define BOTH (SMALL | ISA8888_OPEN_PNP)
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++bad; } } while (0)

typedef struct hw {
  uint32_t cfg[64];
  char log[64];         /* one letter a step */
  int fail, slow;       /* step that fails / is slow, -1 = none */
  int slow_now, writes, slow_decode, dead_window;
  uint16_t alias;
} hw;

static int rd(void *c, uint8_t off, uint32_t *v) { *v = ((hw *)c)->cfg[off >> 2]; return 0; }
static int wr(void *c, uint8_t off, uint32_t v)
{
  hw *h = (hw *)c;
  ++h->writes;
  if (h->slow_now) { CHECK(!"write after a slow access"); }
  if (h->slow_decode) v = (v & ~0x60000000ul) | 0x20000000ul;
  if (off >= 0x58 && off <= 0x6C) v &= 0xF700FFFFul;   /* the chip's read-only bits: 128 ports at most */
  if (off != h->dead_window) h->cfg[off >> 2] = v;
  return 0;
}
static int step(hw *h, char l, int s)
{
  size_t n = strlen(h->log);
  h->log[n] = l; h->log[n + 1] = 0;
  if (h->slow == s) h->slow_now = 1;
  return h->fail == s;
}
static int s_init(void *c)
{
  hw *h = (hw *)c;
  isa8888_cfg_write d[ISA8888_CFG_DEFAULT_COUNT];
  int i, n = isa8888_cfg_default_init_at(d, h->alias);
  for (i = 0; i < n; ++i) h->cfg[d[i].offset >> 2] = d[i].value;
  return step(h, 'i', ISA8888_STEP_INIT);
}
static int s_br(void *c) { return step((hw *)c, 'b', ISA8888_STEP_BRIDGES); }
static int s_mem(void *c) { return step((hw *)c, 'm', ISA8888_STEP_MEMORY); }
static int s_aspm(void *c) { return step((hw *)c, 'a', ISA8888_STEP_ASPM); }
static int s_dma(void *c) { return step((hw *)c, 'd', ISA8888_STEP_DMA); }
static int s_stop(void *c) { return ((hw *)c)->slow_now; }

static isa8888_setup_ops power_on(hw *h, uint16_t alias)
{
  isa8888_setup_ops o;
  memset(h, 0, sizeof(*h));
  h->cfg[0] = 0x88881283ul;
  h->cfg[0x58 >> 2] = 0xE4000220ul;   /* on at power-on, at a port no bridge passes */
  h->fail = h->slow = -1; h->dead_window = -1;
  h->alias = alias;
  memset(&o, 0, sizeof(o));
  o.ctx = h; o.cfg_read = rd; o.cfg_write = wr;
  o.init = s_init; o.bridges = s_br; o.memory = s_mem; o.aspm = s_aspm; o.dma = s_dma; o.stopped = s_stop;
  return o;
}

int main(void)
{
  hw h;
  isa8888_setup_ops o;
  isa8888_setup_report r;
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  uint16_t al;
  int i, k, pg;

  for (k = 0; k < 2; ++k) {
    al = k ? 0x9000 : 0x8000;
    o = power_on(&h, al);
    h.slow_decode = k;     /* behind an ASM1083 the windows end up slow */
    CHECK(isa8888_setup_state(&o, al, &pg) == ISA8888_SETUP_NONE && !pg);
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_OK);
    CHECK(!strcmp(h.log, "ibmad"));
    CHECK(r.state == ISA8888_SETUP_NONE && r.memory && r.aspm && r.dma);
    CHECK(h.writes == ISA8888_SETUP_WINDOWS && r.open == BOTH);
    CHECK(h.cfg[0x58 >> 2] == (k ? 0xA60095C0ul : 0xE60085C0ul));
    /* again: ready, no write, only the DMA buffer is looked at */
    h.log[0] = 0; h.writes = 0;
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_ALREADY);
    CHECK(!strcmp(h.log, "d") && h.writes == 0 && r.state == ISA8888_SETUP_READY && r.open == BOTH);
    /* the other block's setup is not this one's */
    CHECK(isa8888_setup_state(&o, k ? 0x8000 : 0x9000, &pg) == ISA8888_SETUP_PARTIAL && !pg);
  }

  /* no window touches the DMA registers 8380-83FF; every card port is in one */
  isa8888_setup_windows(0, 0, w);
  for (i = 0; i < ISA8888_SETUP_WINDOWS; ++i) {
    for (k = 0; k < i; ++k)
      CHECK(w[k].reg != w[i].reg && (w[k].base + (1u << w[k].size_log2) <= w[i].base || w[i].base + (1u << w[i].size_log2) <= w[k].base));
    unsigned a = w[i].base, b = a + (1u << w[i].size_log2) - 1u;
    CHECK((a & ((1u << w[i].size_log2) - 1u)) == 0);
    CHECK(b < 0x8380u || a > 0x83FFu);
  }
  {
    static const uint16_t p[] = { 0x1D0, 0x1D1, 0x1D2, 0x220, 0x22F, 0x240, 0x2A0, 0x2A3, 0x2AF, 0x2E8, 0x300, 0x31F, 0x340, 0x347,
                                  0x388, 0x3B4, 0x3C0, 0x3DA, 0x3F0, 0x3F7 };
    for (k = 0; k < (int)(sizeof(p) / sizeof(p[0])); ++k) {
      uint16_t hp = isa8888_setup_port(0, p[k]);
      int in = 0;
      CHECK((hp & 0x3FF) == p[k]);
      for (i = 0; i < ISA8888_SETUP_WINDOWS; ++i) in |= hp >= w[i].base && hp < w[i].base + (1u << w[i].size_log2);
      CHECK(in);
    }
    CHECK(w[4].base <= isa8888_setup_pnp_port(0) && isa8888_setup_pnp_port(0) < w[4].base + 8u && isa8888_setup_pnp_port(0x9000) == 0x9A79);
    CHECK(isa8888_setup_port(0, 0x2E8) == 0x86E8);   /* 46E8h */
    CHECK(isa8888_setup_port(0, 0x3F4) == 0x87F4 && isa8888_setup_port(0x9000, 0x1D0) == 0x95D0);
  }

  /* a boot set up before 2026-12-26, with 58h left alone: ready, but without the
     PicoGUS's control port, and nothing is opened later */
  o = power_on(&h, 0x8000);
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_OK);
  h.cfg[0x58 >> 2] = 0xE4000220ul; h.writes = 0;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_ALREADY && r.open == ISA8888_OPEN_PNP && h.writes == 0);
  /* and by the setup that opened the PicoGUS's four ports alone */
  h.cfg[0x58 >> 2] = 0xE20085D0ul;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_ALREADY && r.open == (ISA8888_OPEN_PGUS | ISA8888_OPEN_PNP) && h.writes == 0);
  /* for a VGA: 102h in place of A79h, known again later; so is a boot by the
     setup from before Plug and Play, which was always so */
  o = power_on(&h, 0x8000);
  o.vga = 1;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_OK && r.open == (SMALL | ISA8888_OPEN_VGA) && h.cfg[0x6C >> 2] == 0xE3008500ul);
  o.vga = 0; h.writes = 0;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_ALREADY && r.open == (SMALL | ISA8888_OPEN_VGA) && h.writes == 0);
  /* one of the others missing is a partial setup, whatever 58h has */
  h.cfg[0x58 >> 2] = 0xE60085C0ul; h.cfg[0x6C >> 2] = 0;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_REFUSED && r.state == ISA8888_SETUP_PARTIAL && h.writes == 0);
  /* for a SCSI card that is woken through 779h: not the PicoGUS's port; known again later */
  for (k = 0; k < 2; ++k) {
    al = k ? 0x9000 : 0x8000;
    o = power_on(&h, al);
    o.scsi = 1;
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_OK && r.open == (ISA8888_OPEN_SCSI | ISA8888_OPEN_PNP | ISA8888_OPEN_NO_280 | ISA8888_OPEN_SCSI_280));
    CHECK(h.cfg[0x68 >> 2] == (k ? 0xE7009280ul : 0xE7008280ul) && isa8888_setup_scsi_base(al, 0x280) == al + 0x280);
    CHECK(h.cfg[0x58 >> 2] == (k ? 0xE2009778ul : 0xE2008778ul) && isa8888_setup_scsi_port(al) == al + 0x779);
    o.scsi = 0; h.writes = 0;
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_ALREADY && r.open == (ISA8888_OPEN_SCSI | ISA8888_OPEN_PNP | ISA8888_OPEN_NO_280 | ISA8888_OPEN_SCSI_280) && h.writes == 0);
    h.cfg[0x68 >> 2] = k ? 0xE7009680ul : 0xE7008680ul;      /* a boot by the setup before 2026-12-30 */
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_ALREADY && r.open == (ISA8888_OPEN_SCSI | ISA8888_OPEN_PNP) && h.writes == 0);
  }
  /* SCSI and IDE in one boot, and the PicoGUS's port: 280h-2FFh is closed for it */
  for (k = 0; k < 2; ++k) {
    al = k ? 0x9000 : 0x8000;
    o = power_on(&h, al);
    o.disks = 1; o.scsi = k;
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_OK && r.open == (SMALL | ISA8888_OPEN_SCSI | ISA8888_OPEN_NO_280 | ISA8888_OPEN_PNP));
    CHECK(h.cfg[0x58 >> 2] == (k ? 0xE60095C0ul : 0xE60085C0ul) && h.cfg[0x68 >> 2] == (k ? 0xE2009778ul : 0xE2008778ul));
    o.disks = o.scsi = 0; h.writes = 0;
    CHECK(isa8888_setup_run(&o, al, &r) == ISA8888_SETUP_ALREADY && r.open == (SMALL | ISA8888_OPEN_SCSI | ISA8888_OPEN_NO_280 | ISA8888_OPEN_PNP) && h.writes == 0);
  }
  for (al = 0; al < 8; ++al) {
  isa8888_setup_windows(0, al, w);
  for (i = 0; i < ISA8888_SETUP_WINDOWS && al != 6 && al != 7; ++i)
    for (k = 0; k < i; ++k)
      CHECK(w[k].base + (1u << w[k].size_log2) <= w[i].base || w[i].base + (1u << w[i].size_log2) <= w[k].base);
  }
  o = power_on(&h, 0x8000);
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_OK);

  /* a script's older setup: refused, nothing written */
  o = power_on(&h, 0x8000);
  s_init(&h); h.cfg[0x5C >> 2] = isa8888_cfg_pos_decode(0x8340, 3, 3, 0); h.log[0] = 0;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_REFUSED && r.state == ISA8888_SETUP_PARTIAL);
  CHECK(h.writes == 0 && h.log[0] == 0);
  /* no answer */
  o = power_on(&h, 0x8000);
  memset(h.cfg, 0xFF, sizeof(h.cfg));
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_REFUSED && r.state == ISA8888_SETUP_SILENT && h.writes == 0);

  /* each step failing: init, bridges and windows end it, the others do not */
  for (i = ISA8888_STEP_INIT; i < ISA8888_STEPS; ++i) {
    int must = i == ISA8888_STEP_INIT || i == ISA8888_STEP_BRIDGES || i == ISA8888_STEP_WINDOWS;
    o = power_on(&h, 0x8000);
    h.fail = i;
    if (i == ISA8888_STEP_WINDOWS) h.dead_window = 0x64;
    k = isa8888_setup_run(&o, 0, &r);
    CHECK(k == (must ? ISA8888_SETUP_FAILED : ISA8888_SETUP_OK));
    CHECK(!must || r.step == i);
    CHECK(r.bad_reg == (i == ISA8888_STEP_WINDOWS ? 0x64 : 0) && (i != ISA8888_STEP_WINDOWS || (r.wrote == 0xE7008780ul && r.read == 0)));
    CHECK(r.dma == (!must && i != ISA8888_STEP_DMA));
    CHECK((i == ISA8888_STEP_MEMORY) <= !r.memory);
    /* slow: always the end, whatever the step returned */
    if (i == ISA8888_STEP_WINDOWS) continue;
    o = power_on(&h, 0x8000);
    h.slow = i;
    CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_FAILED && r.step == i);
    CHECK(strlen(h.log) == (size_t)(i <= ISA8888_STEP_MEMORY ? i : i - 1));
  }
  /* optional steps left out */
  o = power_on(&h, 0x8000);
  o.memory = o.aspm = o.dma = 0;
  CHECK(isa8888_setup_run(&o, 0, &r) == ISA8888_SETUP_OK && !strcmp(h.log, "ib") && !r.memory && !r.dma);

  printf("test_setup: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
