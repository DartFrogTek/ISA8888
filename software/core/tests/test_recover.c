/* SPDX-License-Identifier: MIT */
/* recover.c against a model of the root port, the ASM1083 and the IT8888:
   an unanswered IT8888 read kills the ASM1083, and touching a dead ASM1083 is
   the PC freeze. */
#include <stdio.h>
#include <string.h>
#include "../include/isa8888/recover.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

typedef struct sim {
  uint32_t root[64], asmb[64], it[64];
  int asm_dead, it_stuck;       /* it_stuck: bus resets of at least this many ms cure it; -1 = never */
  int asm_gone;                 /* the bridge never comes back */
  int frozen, writes, it_resets, it_reads;
  unsigned long ms, asm_on;
  int root_rst, asm_rst;
  int deaf;                     /* writes that never arrive: 1 = all, 2 = the bridge's reset bit */
} sim;

static const uint32_t asm_por[16] = { 0x10801B21ul, 0x00100000ul, 0x06040003ul, 0x00010000ul, 0, 0, 0, 0x000001F1ul,
                                      0x0000FFF0ul, 0, 0, 0, 0, 0, 0, 0x00000100ul };
static void healthy(sim *s)
{
  memset(s, 0, sizeof(*s));
  s->root[0] = 0x8C108086ul; s->root[1] = 0x00100007ul; s->root[3] = 0x00810010ul; s->root[6] = 0x00030200ul; s->root[15] = 0x00100100ul;
  memcpy(s->asmb, asm_por, sizeof(asm_por));
  s->asmb[1] = 0x00100507ul; s->asmb[3] = 0x00012010ul; s->asmb[6] = 0x20030302ul; s->asmb[7] = 0x22808080ul;
  s->asmb[8] = 0xD000D000ul; s->asmb[15] = 0x0413010Bul;   /* bit 10 (W1C) set */
  s->it[0] = 0x88881283ul; s->it[20] = 0x01FFF023ul; s->it[16] = 0x83918381ul; s->it[17] = 0x83B183A1ul;
}
static int rd(void *c, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t *v)
{
  sim *s = (sim *)c;
  *v = 0xFFFFFFFFul;
  if (fn || (off & 3)) return 1;
  if (bus == 0 && dev == 28) { *v = s->root[off >> 2]; return 1; }
  if (s->root_rst) return 1;
  if (bus == 2 && dev == 0) {
    if (s->asm_gone) return 1;
    if (s->asm_dead) { s->frozen = 1; return 1; }
    *v = s->asmb[off >> 2];
    return 1;
  }
  if (bus == 3 && dev == 1 && ((s->asmb[6] >> 8) & 0xFF) == 3) {
    if (s->asm_dead) { s->frozen = 1; return 1; }
    s->it_reads++;
    if (s->it_stuck || s->asm_rst) { s->asm_dead = 1; return 1; }
    *v = s->it[off >> 2];
  }
  return 1;
}
static void wr(void *c, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint8_t width, uint32_t v)
{
  sim *s = (sim *)c;
  uint32_t *reg, m, sh = (off & 3) * 8u;
  s->writes++;
  if (s->deaf == 1 || (s->deaf == 2 && bus == 2 && off == 0x3E)) return;
  CHECK(fn == 0 && (width == 1 || width == 2 || width == 4) && off % width == 0);
  CHECK(bus != 3);                                            /* never the IT8888 */
  if (bus == 0) { CHECK(dev == 28 && off == 0x3E && width == 2); reg = s->root; }
  else { if (s->asm_dead) { s->frozen = 1; return; } reg = s->asmb; }
  m = (width == 4 ? 0xFFFFFFFFul : ((1ul << (width * 8)) - 1ul)) << sh;
  if (off == 0x3E) CHECK(!(v & 0x0400));
  reg[off >> 2] = (reg[off >> 2] & ~m) | ((v << sh) & m);
  if (off != 0x3E) return;
  if (bus == 0) {
    if ((v & 0x40) && !s->root_rst) { s->root_rst = 1; }
    if (!(v & 0x40) && s->root_rst) {                       /* a hot reset: the ASM1083 only */
      s->root_rst = 0; s->asm_dead = 0;
      memset(s->asmb, 0, sizeof(s->asmb)); memcpy(s->asmb, asm_por, sizeof(asm_por));
    }
  } else {
    if (v & 0x40) { s->asm_rst = 1; s->asm_on = s->ms; }
    else if (s->asm_rst) {
      s->asm_rst = 0; s->it_resets++;
      s->it[20] = 3; s->it[16] = s->it[17] = 0;
      if (s->it_stuck > 0 && s->ms - s->asm_on >= (unsigned long)s->it_stuck) s->it_stuck = 0;
    }
  }
}
static void delay(void *c, unsigned ms) { ((sim *)c)->ms += ms; }

static void prep(sim *s, isa8888_recover_save *sv, int want)
{
  isa8888_pci_node root, br;
  memset(&root, 0, sizeof(root)); memset(&br, 0, sizeof(br));
  root.dev = 28; br.bus = 2;
  CHECK(isa8888_recover_prepare(rd, s, &root, &br, 3, 1, 0, sv) == want);
  CHECK(sv->valid == want && s->writes == 0);
}
static void bridge_is_back(const sim *s)
{
  CHECK((s->asmb[6] & 0xFFFFFF) == 0x030302ul && s->asmb[8] == 0xD000D000ul && (s->asmb[7] & 0xFFFF) == 0x8080u);
  CHECK((s->asmb[1] & 0xFFFF) == 0x0507u && (s->asmb[3] & 0xFFFF) == 0x2010u && (s->asmb[15] >> 16) == 0x0013u);
  CHECK(!(s->root[15] >> 16 & 0x40) && (s->root[15] >> 16) == 0x0010u);
}

int main(void)
{
  sim s;
  isa8888_recover_save sv;
  isa8888_recover_report r;
  isa8888_recover_ops o;
  int k;
  memset(&o, 0, sizeof(o));
  o.ctx = &s; o.read32 = rd; o.write = wr; o.delay_ms = delay;

  /* healthy: one round, the IT8888 at power-on values, the bridge as before */
  healthy(&s); prep(&s, &sv, 1);
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_OK);
  CHECK(!s.frozen && r.rounds == 1 && s.it_resets == 1 && s.it[20] == 3 && r.it_id == 0x88881283ul && s.ms == 2200);
  bridge_is_back(&s);

  /* the ASM1083 dead, the IT8888 cured by a reset of 0.1, 1 and 5 s */
  for (k = 1; k <= 3; ++k) {
    healthy(&s); prep(&s, &sv, 1);
    s.asm_dead = 1; s.it_stuck = k == 1 ? 100 : k == 2 ? 1000 : 5000;
    CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_OK);
    CHECK(!s.frozen && r.rounds == k && !s.asm_dead);
    bridge_is_back(&s);
  }

  /* never cured: no freeze, and nothing can reach the dead bus afterwards */
  healthy(&s); prep(&s, &sv, 1);
  s.asm_dead = 1; s.it_stuck = -1;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_NO_CARD);
  CHECK(!s.frozen && r.rounds == 3 && r.step == ISA8888_REC_PARK && !s.asm_dead && s.asmb[6] == 0);
  CHECK(s.ms < 21000);

  /* resets that never happen are no success, though everything answers */
  healthy(&s); prep(&s, &sv, 1); s.deaf = 1;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_NOT_RESET && r.step == ISA8888_REC_HOT_RESET);
  CHECK(!s.frozen && s.writes == 2 && s.asmb[6] == 0x20030302ul && s.it[16] == 0x83918381ul);
  healthy(&s); prep(&s, &sv, 1); s.deaf = 2;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_NOT_RESET && r.step == ISA8888_REC_PARK && r.rounds == 3);
  CHECK(!s.frozen && s.asmb[6] == 0);

  /* the bridge does not come back: the IT8888 is not read */
  healthy(&s); prep(&s, &sv, 1);
  s.asm_dead = 1; s.asm_gone = 1; s.it_reads = 0;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_NO_BRIDGE);
  CHECK(!s.frozen && s.it_reads == 0);

  /* not possible: no copy, or the root port leads elsewhere now; nothing written */
  healthy(&s); prep(&s, &sv, 1); sv.valid = 0;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_UNSUPPORTED && s.writes == 0);
  healthy(&s); prep(&s, &sv, 1); s.root[6] = 0x00050400ul;
  CHECK(isa8888_recover_run(&o, &sv, &r) == ISA8888_RECOVER_UNSUPPORTED && s.writes == 0);

  /* prepare refuses: another bridge in between, a silent IT8888, a bridge for another bus */
  healthy(&s); s.root[6] = 0x00040100ul; prep(&s, &sv, 0);
  healthy(&s); s.it[0] = 0xFFFFFFFFul; prep(&s, &sv, 0);
  healthy(&s); s.asmb[6] = 0x20040402ul; prep(&s, &sv, 0);

  for (k = 0; k < ISA8888_REC_STEPS; ++k) CHECK(isa8888_recover_step_name(k)[0] != '?');
  printf(fails ? "test_recover: %d failure(s)\n" : "test_recover: PASS\n", fails);
  return fails != 0;
}
