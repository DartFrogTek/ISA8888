/* SPDX-License-Identifier: MIT */
/* isa8888_ide.c on made-up drives (ide_card.h). */
#include "../cards/isa8888_ide.h"
#include "ide_card.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)
#define CMD 0x85E8
#define CTL 0x87EE

typedef struct box { ide_card c; long left, n; int last_write; uint64_t us; } box;
static int gone(box *b, int wr) { if (b->left >= 0 && b->n >= b->left) return 1; ++b->n; b->us += 2; b->last_write = wr; return 0; }
static int reg(uint16_t p) { return p == CTL ? 8 : p >= CMD && p < CMD + 8 ? p - CMD : -1; }
static int b_rd(void *x, uint16_t p, uint8_t *v) { box *b = (box *)x; if (gone(b, 0)) return 1; CHECK(reg(p) >= 0); *v = ide_rd(&b->c, reg(p)); return 0; }
static int b_wr(void *x, uint16_t p, uint8_t v) { box *b = (box *)x; if (gone(b, 1)) return 1; CHECK(reg(p) >= 0); ide_wr(&b->c, reg(p), v); return 0; }
static int b_rd16(void *x, uint16_t p, uint16_t *v) { box *b = (box *)x; if (gone(b, 0)) return 1; CHECK(p == CMD); *v = ide_rd16(&b->c); return 0; }
static int b_wr16(void *x, uint16_t p, uint16_t v) { box *b = (box *)x; if (gone(b, 1)) return 1; CHECK(p == CMD); ide_wr16(&b->c, v); return 0; }
static uint64_t b_now(void *x) { return ((box *)x)->us += 50; }
static void b_sleep(void *x, uint32_t ms) { ((box *)x)->us += ms * 1000u; }
static isa8888_backend on(box *b, int k0, int k1) {
  isa8888_backend be;
  memset(&be, 0, sizeof(be)); memset(b, 0, sizeof(*b));
  b->left = -1; b->c.kind[0] = k0; b->c.kind[1] = k1; b->c.spin = 3; b->c.status = 0x50;
  be.ctx = b; be.port_read = b_rd; be.port_write = b_wr; be.port_read16 = b_rd16; be.port_write16 = b_wr16; be.now_us = b_now; be.sleep_ms = b_sleep;
  return be;
}

int main(void) {
  static box b;
  static uint8_t buf[128 * 512];
  static const uint8_t cap[12] = {0x25}, rd[12] = {0x28, 0, 0, 0, 0, 16, 0, 0, 5, 0}, tur[12] = {0}, sense[12] = {3, 0, 0, 0, 18}, wr[12] = {0x2A, 0, 0, 0, 0, 0, 0, 0, 1};
  isa8888_backend be;
  isa8888_ide s;
  isa8888_ide_drive d;
  uint32_t i, got;
  int k0, k1, u, rc;
  long all, k;

  for (k0 = 0; k0 < 4; ++k0) for (k1 = 0; k1 < 4; ++k1) {
    be = on(&b, k0, k1);
    rc = isa8888_ide_open(&s, &be, CMD, CTL);
    CHECK(rc == (k0 || k1 ? 0 : ISA8888_IDE_NONE) && !b.last_write);
    if (rc) continue;
    for (u = 0; u < 2; ++u) {
      int kind = u ? k1 : k0;
      rc = isa8888_ide_identify(&s, u, &d);
      if (rc != (kind ? 0 : ISA8888_IDE_NONE)) printf("%d/%d unit %d: %d %s\n", k0, k1, u, rc, s.why ? s.why : "");
      CHECK(rc == (kind ? 0 : ISA8888_IDE_NONE) && !b.last_write);
      if (!kind) continue;
      CHECK(d.packet == (kind == 3) && d.lba == (kind == 1) && !strcmp(d.model, kind == 3 ? "MATSHITA CR-585" : "QUANTUM FIREBALL ST3.2A") && !strcmp(d.firmware, "1.05"));
      if (kind == 3) {
        CHECK(d.kind == 5);
        b.c.sense = 6;
        CHECK(isa8888_ide_packet(&s, u, tur, NULL, 0, &got) == ISA8888_IDE_ERROR && s.error >> 4 == 6);
        CHECK(isa8888_ide_packet(&s, u, sense, buf, 18, &got) == 0 && got == 18 && buf[2] == 6);
        CHECK(isa8888_ide_packet(&s, u, tur, NULL, 0, &got) == 0 && !got);
        CHECK(isa8888_ide_packet(&s, u, cap, buf, 8, &got) == 0 && got == 8 && buf[2] == 4 && buf[6] == 8);
        CHECK(isa8888_ide_packet(&s, u, rd, buf, sizeof(buf), &got) == 0 && got == 5 * 2048 && !b.last_write);
        for (i = 0; i < 5 * 2048 && buf[i] == ide_byte(16 + i / 2048, i % 2048); ++i) { }
        CHECK(i == 5 * 2048);
        buf[3000] = 0x99;
        CHECK(isa8888_ide_packet(&s, u, rd, buf, 3000, &got) == 0 && got == 3000 && buf[3000] == 0x99);
        CHECK(isa8888_ide_packet(&s, u, wr, buf, 0, &got) == ISA8888_IDE_ERROR);
        CHECK(isa8888_ide_read(&s, u, &d, 0, 1, buf) == ISA8888_IDE_ERROR);
        continue;
      }
      CHECK(d.sectors == (kind == 1 ? 0x5F9000u : 1000u * 16 * 63));
      for (k = 0; k < 2; ++k) {
        uint32_t lba = k ? d.sectors - 128 : 0;
        CHECK(isa8888_ide_read(&s, u, &d, lba, 128, buf) == 0 && !b.last_write);
        for (i = 0; i < sizeof(buf) && buf[i] == ide_byte(lba + i / 512, i % 512); ++i) { }
        CHECK(i == sizeof(buf));
      }
      CHECK(isa8888_ide_read(&s, u, &d, d.sectors - 127, 128, buf) == ISA8888_IDE_ERROR && isa8888_ide_read(&s, u, &d, 0, 129, buf) == ISA8888_IDE_ERROR);
      b.c.bad_lba = 70;
      CHECK(isa8888_ide_read(&s, u, &d, 0, 128, buf) == ISA8888_IDE_ERROR && s.error == 0x40);
      b.c.bad_lba = 0;
      CHECK(isa8888_ide_read(&s, u, &d, 64, 8, buf) == 0);
    }
    CHECK(!b.c.irq_on && b.c.resets == 1 && b.c.writes_seen == (uint32_t)((k0 == 3) + (k1 == 3)));   /* the write commands of this test */
  }
  /* 8 data lines; a drive that hangs; no 16-bit access */
  for (k = 1; k < 4; ++k) {
    be = on(&b, (int)k, 0); b.c.lines8 = 1;
    CHECK(isa8888_ide_open(&s, &be, CMD, CTL) == 0 && isa8888_ide_identify(&s, 0, &d) == ISA8888_IDE_8BIT);
  }
  be = on(&b, 1, 0);
  CHECK(isa8888_ide_open(&s, &be, CMD, CTL) == 0);
  b.c.stuck = 1;
  CHECK(isa8888_ide_identify(&s, 0, &d) == ISA8888_IDE_ERROR && s.why);
  be.port_read16 = NULL;
  CHECK(isa8888_ide_open(&s, &be, CMD, CTL) == ISA8888_IDE_ERROR);
  /* an access that fails ends it, wherever */
  for (k0 = 1; k0 < 4; k0 += 2) {
    all = 1;
    for (k = 0; k < all + 1; k += k < 200 ? 1 : 7) {
      be = on(&b, k0, 0); b.left = all == 1 ? -1 : k;
      rc = isa8888_ide_open(&s, &be, CMD, CTL);
      if (!rc) rc = isa8888_ide_identify(&s, 0, &d);
      if (!rc) rc = k0 == 3 ? isa8888_ide_packet(&s, 0, sense, buf, 18, &got) : isa8888_ide_read(&s, 0, &d, 0, 2, buf);
      if (all == 1) { CHECK(!rc); all = b.n; k = -1; continue; }
      if (k < all) CHECK(rc == -1 && b.n == k);
    }
  }
  printf("test_ide: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
