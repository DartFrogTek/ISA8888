/* SPDX-License-Identifier: MIT */
/* isa8888_pnp.c on made-up cards (pnp_card.h), alone, together and next to
   cards without Plug and Play. */
#include "../cards/isa8888_pnp.h"
#include "../include/isa8888/setup.h"
#include "pnp_card.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++bad; } } while (0)

typedef struct bus {
  pnp_bus p;
  uint16_t alias;
  uint64_t us;
  long left;                /* accesses until one fails, -1 = never */
  long n;
  int dsp_n, dsp_reset, mix_i, unread;
  uint16_t busy;            /* another card answers at this port */
  int midi;                 /* a PicoGUS's MIDI port at 330h */
  int net;                  /* the last card is an NE2000; 2 = and another one is at 300h */
  uint8_t dsp_q[2], mix81;
} bus;

static int open_port(const bus *b, uint16_t hp)
{
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  int i, n = isa8888_setup_windows(b->alias, 0, w);
  for (i = 0; i < n; ++i)
    if (hp >= w[i].base && hp < w[i].base + (1u << w[i].size_log2)) return 1;
  return 0;
}
/* the DSP and mixer of card 0's part 0, offset in its first range, or -1 */
static int dsp(const bus *b, uint16_t hp) { return b->p.n ? pnp_at(&b->p, 0, 0, 0, 16, hp) : -1; }
static int rd(void *c, uint16_t hp, uint8_t *v)
{
  bus *b = (bus *)c;
  int o;
  if (b->left >= 0 && b->left-- == 0) return -1;
  ++b->n; ++b->us;
  b->unread = 0;
  CHECK(open_port(b, hp));
  *v = 0xFF;
  if (b->busy && hp == b->busy) *v = 0x20;
  if (b->midi && (hp & 0x3FF) == 0x331) *v = 0x80;
  if (b->net && (hp & 0x3FF) == 0x300 && (b->net == 2 || pnp_at(&b->p, b->p.n - 1, 0, 0, 32, hp) == 0)) *v = 0x21;
  if (pnp_read(&b->p, (uint16_t)(hp & 0x3FF), v)) return 0;
  if ((o = dsp(b, hp)) < 0) return 0;
  if (o == 0xE) *v = b->dsp_n ? 0xFF : 0x7F;     /* as the CT4170 reads on 2026-12-26 */
  if (o == 0xC) *v = b->dsp_n ? 0xFF : 0x7F;
  if (o == 0xA) { *v = b->dsp_q[0]; b->dsp_q[0] = b->dsp_q[1]; if (b->dsp_n) --b->dsp_n; }
  if (o == 4) *v = (uint8_t)b->mix_i;
  if (o == 5) *v = b->mix_i == 0x81 ? b->mix81 : b->mix_i == 0x80 ? 0xF0 : 0;
  return 0;
}
static int wr(void *c, uint16_t hp, uint8_t v)
{
  bus *b = (bus *)c;
  int o;
  if (b->left >= 0 && b->left-- == 0) return -1;
  ++b->n; ++b->us;
  CHECK(open_port(b, hp));
  if ((hp & 0xFFF) == 0x279 || (hp & 0xFFF) == 0xA79) { CHECK(!b->unread); b->unread = 1; }
  if ((hp & 0xFFF) == 0x279) pnp_address(&b->p, v);
  if ((hp & 0xFFF) == 0xA79) pnp_data(&b->p, v);
  if ((o = dsp(b, hp)) < 0) return 0;
  if (o == 6) { if (v) b->dsp_n = 0; if (!v && b->dsp_reset) { b->dsp_n = 1; b->dsp_q[0] = 0xAA; } b->dsp_reset = v; }
  if (o == 0xC && v == 0xE1) { b->dsp_n = 2; b->dsp_q[0] = 4; b->dsp_q[1] = 16; }
  if (o == 4) b->mix_i = v;
  if (o == 5 && b->mix_i == 0x81) b->mix81 = v;
  return 0;
}
static void spin(void *c, uint32_t us) { ((bus *)c)->us += us; }

static isa8888_backend on(bus *b, uint16_t alias)
{
  isa8888_backend be;
  memset(&be, 0, sizeof(be));
  memset(b, 0, sizeof(*b));
  b->alias = alias; b->left = -1;
  b->dsp_n = 1; b->dsp_q[0] = 0xAA;       /* a byte waits after it is switched on */
  be.ctx = b; be.port_read = rd; be.port_write = wr; be.spin_us = spin;
  return be;
}
static uint16_t base(const bus *b, int card, int part, int r)
{
  const uint8_t *g = b->p.c[card].reg[part];
  return (uint16_t)((unsigned)g[0x60 + 2 * r] << 8 | g[0x61 + 2 * r]);
}
static void modem(pnp_card *c)
{
  pnp_begin(c, "JTN0001", 0x12345678u, "Modem");
  pnp_part(c, "JTN0001", "PNP0501");
  pnp_choice(c, 0); pnp_irq(c, 1u << 4); pnp_io(c, 0x3F8, 0x3F8, 8, 8);
  pnp_choice(c, 1); pnp_irq(c, 1u << 3); pnp_io(c, 0x2F8, 0x2F8, 8, 8);
  pnp_choice_end(c);
  pnp_end(c);
}

int main(void)
{
  static bus b;
  static isa8888_pnp p;
  static isa8888_found f;
  isa8888_backend be;
  char id[8];
  long all;
  int k, i;

  /* no card: nothing found, nothing on, every read port tried */
  be = on(&b, 0x8000);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_cards == 0 && p.n_parts == 0 && !p.read_port && !f.sb && !b.unread);

  /* the sound card alone, 10 and 16 address bits, both port blocks */
  for (k = 0; k < 4; ++k) {
    uint16_t al = k & 2 ? 0x9000 : 0x8000;
    be = on(&b, al);
    b.p.n = 1; pnp_vibra16(&b.p.c[0], k & 1); pnp_power_on(&b.p);
    b.mix81 = 0x22;                       /* its mixer names a 16-bit channel */
    memset(&f, 0, sizeof(f));
    CHECK(isa8888_pnp_setup(&be, al, &f, &p) == 0);
    CHECK(p.n_cards == 1 && p.n_parts == 2 && !p.more && p.card[0].sum_ok && p.read_port == 0x273);
    CHECK(!strcmp(p.card[0].name, "Creative ViBRA16C PnP") && p.card[0].serial == 0x0E8C0070u);
    isa8888_pnp_id(p.card[0].id, id); CHECK(!strcmp(id, "CTL0070"));
    isa8888_pnp_id(p.part[1].compat, id); CHECK(!strcmp(id, "PNPB02F"));
    CHECK(p.part[0].state == ISA8888_PNP_SET && p.part[0].irq == 5 && p.part[0].dma == 1 && p.part[0].n_io == 3);
    CHECK(p.part[0].io[0] == 0x220 && p.part[0].io[1] == 0x330 && p.part[0].io[2] == 0x388);
    CHECK(base(&b, 0, 0, 0) == (k & 1 ? al + 0x220 : 0x220) && base(&b, 0, 0, 2) == (k & 1 ? al + 0x788 : 0x388));
    CHECK(b.p.c[0].reg[0][0x70] == 5 && b.p.c[0].reg[0][0x74] == 1 && b.p.c[0].reg[0][0x75] == 4);
    CHECK(p.part[1].state == ISA8888_PNP_SET && p.part[1].io[0] == 0x200 && !p.part[1].irq && !p.part[1].dma);
    CHECK(b.p.c[0].state == PNP_WAIT_KEY);
    CHECK(f.sb && f.sb_major == 4 && f.sb_pnp && f.sb_irq == 5 && f.sb_dma == 1);
    CHECK(isa8888_sb16_config(&be, al, &f) == 0 && f.sb_cfg == ISA8888_SB_CFG_PNP && f.sb_irq == 5 && f.sb_dma == 1 && b.mix81 == 0x02);
    CHECK(isa8888_found_channels(&f, 0x0F) == 0x02);
    /* again in the same boot: read only, nothing switched */
    b.p.activations = 0;
    CHECK(isa8888_find_cards(&be, al, ISA8888_OPEN_PNP, &f) == 0 && f.sb && !f.sb_pnp);
    CHECK(isa8888_pnp_setup(&be, al, &f, &p) == 0 && p.part[0].state == ISA8888_PNP_ON && p.part[0].io[2] == 0x388);
    CHECK(p.part[0].irq == 5 && p.part[0].dma == 1 && f.sb_pnp && f.sb_dma == 1 && b.p.activations == 0);
    /* the card alone lost its power: set again */
    pnp_power_on(&b.p);
    CHECK(isa8888_find_cards(&be, al, ISA8888_OPEN_PNP, &f) == 0 && !f.sb);
    CHECK(isa8888_pnp_setup(&be, al, &f, &p) == 0 && p.part[0].state == ISA8888_PNP_SET && f.sb && b.p.activations == 2);
  }

  /* next to a GUS: IRQ 7 and DMA 3 */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f)); f.gus = 1; f.fdc = 1; f.ne2k = 1;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.part[0].irq == 7 && p.part[0].dma == 3 && f.sb_irq == 7 && f.sb_dma == 3);
  CHECK(isa8888_found_channels(&f, 0x0F) == 0x0E);

  /* another card's MIDI is at 330h: this one's stays off, the rest is as before, and the next setup leaves it so */
  for (k = 0; k < 2; ++k) {
    be = on(&b, 0x8000); b.midi = 1;
    b.p.n = 1; pnp_vibra16(&b.p.c[0], k); pnp_power_on(&b.p);
    memset(&f, 0, sizeof(f)); f.gus = f.ne2k = 1;
    for (i = 0; i < 2; ++i) {
      CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.part[0].state == (i ? ISA8888_PNP_ON : ISA8888_PNP_SET) && p.part[0].n_io == 3);
      CHECK(p.part[0].io[0] == 0x220 && p.part[0].io[1] == 0 && p.part[0].io[2] == 0x388 && p.part[0].irq == 7 && p.part[0].dma == 3);
      CHECK(f.sb && f.sb_pnp && base(&b, 0, 0, 1) == 0);
    }
  }
  /* the same when the description is wrong about the address bits */
  be = on(&b, 0x8000); b.midi = 1;
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 0); b.p.c[0].all16 = 1; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && f.sb && base(&b, 0, 0, 0) == 0x8220 && base(&b, 0, 0, 1) == 0);

  /* a jumpered Sound Blaster has 220h: this one goes to 240h, without 330h */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 0); pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f)); f.sb = 1; f.sb_major = 4; f.sb_irq = 5; f.sb_dma = 1;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.part[0].state == ISA8888_PNP_SET && p.part[0].io[0] == 0x240);
  CHECK(p.part[0].n_io == 1 && p.part[0].irq == 7 && p.part[0].dma == 3 && !f.sb_pnp && f.sb_irq == 5);

  /* with a GUS and a jumpered Sound Blaster no DMA is left: it stays off */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 0); pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f)); f.gus = f.sb = 1; f.sb_major = 4; f.sb_irq = 7; f.sb_dma = 3;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.part[0].state == ISA8888_PNP_NO_FIT && !p.part[0].n_io);
  CHECK(!(b.p.c[0].reg[0][0x30] & 1) && p.part[1].state == ISA8888_PNP_SET);

  /* the description says 10 address bits, the card looks at 16: tried again */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 0); b.p.c[0].all16 = 1; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && f.sb && base(&b, 0, 0, 0) == 0x8220 && p.part[0].base[2] == 0x8788);
  /* it says 16 and keeps 10, and looks at 10 */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); b.p.c[0].all16 = 0; b.p.c[0].keep10 = 1; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && f.sb && p.part[0].base[0] == 0x220 && p.part[0].state == ISA8888_PNP_SET);
  /* registers that do not take the values: not switched on */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); b.p.c[0].stuck = 1; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && !f.sb && p.part[0].state == ISA8888_PNP_REFUSED);

  /* two sound cards and a modem on one bus: each gets its own number and place;
     COM1 is in the floppy's window, so with a floppy controller it is still free */
  be = on(&b, 0x8000);
  b.p.n = 3; pnp_vibra16(&b.p.c[0], 1); pnp_vibra16(&b.p.c[2], 1); modem(&b.p.c[1]);
  b.p.c[2].text[4] ^= 1;                  /* another serial number, and its checksum */
  { uint8_t s = 0x6A; for (i = 0; i < 64; ++i) s = (uint8_t)(s >> 1 | (((s ^ s >> 1) & 1) ^ (b.p.c[2].text[i >> 3] >> (i & 7) & 1)) << 7); b.p.c[2].text[8] = s; }
  pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f)); f.fdc = 1;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_cards == 3 && p.n_parts == 5);
  {
    int sb = 0, com = 0;
    for (i = 0; i < p.n_parts; ++i) {
      isa8888_pnp_id(p.part[i].id, id);
      if (!strcmp(id, "CTL0001")) { ++sb; CHECK(p.part[i].state == ISA8888_PNP_SET && p.part[i].io[0] == (sb == 1 ? 0x220 : 0x240) && p.part[i].dma == (sb == 1 ? 1 : 3)); }
      if (!strcmp(id, "JTN0001")) { ++com; CHECK(p.part[i].state == ISA8888_PNP_SET && p.part[i].io[0] == 0x3F8 && p.part[i].irq == 4); }
    }
    CHECK(sb == 2 && com == 1);
    CHECK(b.p.c[0].csn && b.p.c[1].csn && b.p.c[2].csn && b.p.c[0].csn != b.p.c[2].csn);
  }
  /* once more, with all on.  The modem's description has no DMA, but its register
     reads 1 (a CIR3000 on 2026-12-26): that is not a channel */
  b.p.c[1].reg[0][0x74] = 1;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_parts == 5);
  for (i = 0; i < p.n_parts; ++i) {
    isa8888_pnp_id(p.part[i].id, id);
    if (!strcmp(id, "JTN0001")) CHECK(p.part[i].state == ISA8888_PNP_ON && p.part[i].irq == 4 && !p.part[i].dma);
    if (!strcmp(id, "CTL0001")) CHECK(p.part[i].state == ISA8888_PNP_ON && p.part[i].irq && p.part[i].dma);
  }

  /* something else on the first read port: the next one is used */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); pnp_power_on(&b.p); b.p.busy_port = 0x273;
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_cards == 1 && p.read_port == 0x263 && f.sb);

  /* a network card that starts up switched on at 300h, wants memory for a boot ROM and
     has IRQ 5 (2026-12-26: an EDI0119): it stays as it is, and its IRQ is not given away */
  be = on(&b, 0x8000);
  b.p.n = 2; pnp_vibra16(&b.p.c[0], 1);
  pnp_begin(&b.p.c[1], "EDI0119", 7, "ETHERNET"); pnp_part(&b.p.c[1], "EDI0119", "PNP80D6"); pnp_irq(&b.p.c[1], 1u << 5); pnp_io(&b.p.c[1], 0x300, 0x300, 32, 32); pnp_mem(&b.p.c[1]); pnp_end(&b.p.c[1]);
  pnp_power_on(&b.p);
  b.p.c[1].reg[0][0x30] = 1; b.p.c[1].reg[0][0x60] = 3; b.p.c[1].reg[0][0x70] = 5;
  memset(&f, 0, sizeof(f)); f.ne2k = 1;
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_cards == 2 && p.n_parts == 3 && f.sb && f.sb_irq == 7 && f.sb_dma == 1);
  for (i = 0; i < 3; ++i) if (p.part[i].compat == 0x41D080D6u) CHECK(p.part[i].state == ISA8888_PNP_ON && p.part[i].io[0] == 0x300 && p.part[i].irq == 5);
  CHECK(b.p.c[1].reg[0][0x30] == 1 && b.p.c[1].reg[0][0x60] == 3 && b.p.activations == 2);

  /* the same card silent and off, next to a sound card with a placeholder part, and with
     a modem that could use IRQ 3: it gets 300h and IRQ 3, whether 300h answered before
     or not; with another NE2000 at 300h it goes elsewhere */
  for (k = 0; k < 3; ++k) {
    be = on(&b, 0x8000);
    b.p.n = 3; b.net = k == 2 ? 2 : 1;
    pnp_begin(&b.p.c[0], "CTL0024", 1, "Creative SB16 PnP"); b.p.c[0].all16 = 1;
    pnp_part(&b.p.c[0], "CTL0031", NULL); pnp_irq(&b.p.c[0], 1u << 5 | 1u << 7); pnp_dma(&b.p.c[0], 0x0B, 8); pnp_io(&b.p.c[0], 0x220, 0x220, 1, 16);
    pnp_part(&b.p.c[0], "PNPFFFF", NULL); pnp_io(&b.p.c[0], 0x100, 0x3F8, 8, 1);
    pnp_part(&b.p.c[0], "CTL7001", "PNPB02F"); pnp_io(&b.p.c[0], 0x200, 0x200, 1, 8);
    pnp_end(&b.p.c[0]);
    pnp_begin(&b.p.c[1], "JTN0001", 2, "Modem"); pnp_part(&b.p.c[1], "JTN0001", NULL); pnp_irq(&b.p.c[1], 1u << 3 | 1u << 4); pnp_io(&b.p.c[1], 0x300, 0x310, 8, 8); pnp_end(&b.p.c[1]);
    pnp_begin(&b.p.c[2], "EDI0119", 7, "ETHERNET"); pnp_part(&b.p.c[2], "EDI0119", "PNP80D6"); pnp_irq(&b.p.c[2], 1u << 3 | 1u << 4 | 1u << 5); pnp_io(&b.p.c[2], 0x240, 0x3E0, 32, 32); pnp_mem(&b.p.c[2]); pnp_end(&b.p.c[2]);
    pnp_power_on(&b.p);
    memset(&f, 0, sizeof(f)); f.ne2k = k != 1;
    CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_parts == 5 && f.ne2k && f.sb);
    for (i = 0; i < 5; ++i) {
      isa8888_pnp_id(p.part[i].id, id);
      if (!strcmp(id, "PNPFFFF")) CHECK(p.part[i].state == ISA8888_PNP_OFF);
      if (!strcmp(id, "CTL7001")) CHECK(p.part[i].state == ISA8888_PNP_SET && p.part[i].io[0] == 0x200);
      if (!strcmp(id, "EDI0119")) CHECK(p.part[i].state == ISA8888_PNP_SET && (p.part[i].io[0] == 0x300) == (k != 2) && (p.part[i].irq == 3) == (k != 2));
      if (!strcmp(id, "JTN0001")) CHECK(p.part[i].state == ISA8888_PNP_NO_FIT);
    }
  }

  /* next to a floppy controller, a GUS and a PicoGFX it gets 300h and IRQ 3 as ever; with
     another NE2000 there it does not land on the PicoGFX's 2A0h-2AFh */
  for (k = 0; k < 2; ++k) {
    be = on(&b, 0x8000);
    b.p.n = 1; b.net = k ? 2 : 1;
    pnp_begin(&b.p.c[0], "EDI0119", 7, "ETHERNET"); pnp_part(&b.p.c[0], "EDI0119", "PNP80D6"); pnp_irq(&b.p.c[0], 1u << 3 | 1u << 4 | 1u << 5); pnp_io(&b.p.c[0], 0x2A0, 0x3E0, 32, 32); pnp_end(&b.p.c[0]);
    pnp_power_on(&b.p);
    memset(&f, 0, sizeof(f)); f.fdc = f.gus = f.pgfx = 1; f.ne2k = k;
    CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_parts == 1 && p.part[0].state == ISA8888_PNP_SET && f.ne2k);
    CHECK(p.part[0].io[0] == (k ? 0x2C0 : 0x300) && p.part[0].irq == (k ? 4 : 3));
  }

  /* a part with memory stays off; a wrong checksum is told and set all the same;
     a description that ends too early is left alone */
  be = on(&b, 0x8000);
  b.p.n = 1;
  pnp_begin(&b.p.c[0], "ABC1234", 1, "Memory card"); pnp_part(&b.p.c[0], "ABC1234", NULL); pnp_mem(&b.p.c[0]); pnp_io(&b.p.c[0], 0x300, 0x300, 1, 8); pnp_end(&b.p.c[0]);
  pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.part[0].state == ISA8888_PNP_MEMORY && !b.p.activations);
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); b.p.c[0].text[b.p.c[0].len - 1] ^= 0x55; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && !p.card[0].sum_ok && f.sb);
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); b.p.c[0].len = 60; pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && !p.card[0].sum_ok && !b.p.activations && p.part[0].state == ISA8888_PNP_OFF);

  /* an access that fails ends it, wherever: nothing more is sent */
  be = on(&b, 0x8000);
  b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); pnp_power_on(&b.p);
  memset(&f, 0, sizeof(f));
  CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0);
  all = b.n;
  for (k = 0; k < all; k += k < 400 ? 1 : 7) {
    be = on(&b, 0x8000);
    b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); pnp_power_on(&b.p); b.left = k;
    memset(&f, 0, sizeof(f));
    CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == -1 && b.n == k);
  }

  /* a sound card's IDE part: left off (IRQ 10 and up), then on by hand without one; a
     second run finds it on and leaves it; the other parts stay as they were */
  for (i = 0; i < 2; ++i) {
    static const uint16_t at[2] = { 0x85E8, 0x87EE };
    isa8888_pnp_part *t = &p.part[2];
    be = on(&b, 0x8000);
    b.p.n = 1; pnp_vibra16(&b.p.c[0], 1); b.p.c[0].len -= 2;
    pnp_part(&b.p.c[0], "CTL2011", "PNP0600"); pnp_irq(&b.p.c[0], 0x9C00); pnp_io(&b.p.c[0], 0x168, 0x1E8, 8, 8); pnp_io(&b.p.c[0], 0x36E, 0x3EE, 8, 2); pnp_end(&b.p.c[0]);
    pnp_power_on(&b.p);
    memset(&f, 0, sizeof(f));
    CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && p.n_parts == 3 && t->state == ISA8888_PNP_NO_FIT && t->compat == 0x41D00600u && b.p.activations == 2);
    for (k = 0; k < 2; ++k) {             /* a serial port at 3E8h has 3EEh, another IDE port is at 1E8h: it stays off */
      b.busy = k ? 0x85EF : 0x87EE;
      CHECK(isa8888_pnp_switch_on(&be, 0x8000, &p, t, at, 2) == 0 && t->state == ISA8888_PNP_NO_FIT && b.p.activations == 2);
    }
    b.busy = 0;
    if (i) b.p.c[0].stuck = 1;
    CHECK(isa8888_pnp_switch_on(&be, 0x8000, &p, t, at, 2) == 0 && b.p.c[0].state == PNP_WAIT_KEY);
    if (i) { CHECK(t->state == ISA8888_PNP_REFUSED && b.p.activations == 2); continue; }
    CHECK(t->state == ISA8888_PNP_SET && t->base[0] == 0x85E8 && t->io[0] == 0x1E8 && t->io[1] == 0x3EE && b.p.activations == 3 && pnp_at(&b.p, 0, 2, 0, 8, 0x85EF) == 7);
    CHECK(isa8888_pnp_setup(&be, 0x8000, &f, &p) == 0 && t->state == ISA8888_PNP_ON && t->io[0] == 0x1E8 && t->io[1] == 0x3EE && b.p.activations == 3 && dsp(&b, 0x8220) == 0);
    all = b.n;
    CHECK(isa8888_pnp_switch_on(&be, 0x8000, &p, t, at, 2) == 0 && b.n == all);
    b.left = 20; t->state = ISA8888_PNP_NO_FIT;
    CHECK(isa8888_pnp_switch_on(&be, 0x8000, &p, t, at, 2) == -1);
  }
  printf("one card: %ld accesses\n", all);
  printf("test_pnp: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
