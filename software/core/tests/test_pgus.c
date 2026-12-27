/* SPDX-License-Identifier: MIT */
/* isa8888_pgus.c on a made-up PicoGUS (pgus_card.h). */
#include "../cards/isa8888_pgus.h"
#include "pgus_card.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)
typedef struct box { pgus_card c; long left, n; int last_write; uint64_t us; uint8_t empty, sel, r[256][2]; } box;
static int b_rd(void *x, uint16_t p, uint8_t *v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->us += 2; b->last_write = 0; *v = b->empty; p &= 0x3FF;
  if (p == 0x1D0) *v = b->sel;
  else if (p == 0x1D1 || p == 0x1D2) *v = b->r[b->sel][p - 0x1D1];
  else (void)pc_rd(&b->c, p, v, b->us);
  return 0;
}
static int b_wr(void *x, uint16_t p, uint8_t v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->us += 2; b->last_write = 1; p &= 0x3FF;
  if (p == 0x1D0) b->sel = v;
  else if (p == 0x1D1 || p == 0x1D2) b->r[b->sel][p - 0x1D1] = v;
  else (void)pc_wr(&b->c, p, v, b->us);
  return 0;
}
static uint64_t b_now(void *x) { return ((box *)x)->us += 1; }
static isa8888_backend on(box *b) {
  isa8888_backend be;
  memset(&be, 0, sizeof(be)); memset(b, 0, sizeof(*b));
  b->left = -1; b->empty = 0xFF; b->us = 1000;
  b->c.has = 0x7F; b->c.mpu = 0x330; b->c.tandy = 0x2C0; b->c.cms = 0x220; b->c.opl = 0x388; b->c.mouse = 0x3F8; b->c.cd = 0x250; b->c.disc = b->c.stick = 1;
  be.ctx = b; be.port_read = b_rd; be.port_write = b_wr; be.now_us = b_now;
  return be;
}
static uint8_t buf[8 * 2048], ref[8 * 2048];

int main(void) {
  static box b;
  static const uint8_t none[3] = {0xFF, 0x00, 0x7F}, note[3] = {0x90, 60, 100};
  isa8888_backend be;
  isa8888_mpu m;
  isa8888_mouse mo;
  char ver[13];
  uint8_t st, f, l;
  uint16_t w;
  uint32_t n;
  int k, i;
  long all, j;

  for (k = 0; k < 3; ++k) {              /* an empty bus */
    be = on(&b); b.c.has = 0; b.empty = none[k];
    CHECK(isa8888_mpu_open(&be, 0x8330, &m) == 1);
    CHECK(isa8888_cms_find(&be, 0x8220) == 1 && isa8888_opl_find(&be, 0x8788) == 1);
    CHECK(isa8888_mke_open(&be, 0x8250, ver) == 1 && !b.last_write);
    CHECK(isa8888_mouse_open(&be, 0x87F8, &mo) == 1 && !b.last_write);
  }
  CHECK(isa8888_pgus_has(1) == 3 && isa8888_pgus_has(4) == 0x2F && isa8888_pgus_has(5) == 0x53 && isa8888_pgus_has(6) == 0x63 && !isa8888_pgus_has(7) && !isa8888_pgus_has(99));
  be = on(&b);
  CHECK(isa8888_pgus_set(&be, 0x85D0, ISA8888_PGUS_SET_MOUSEPORT, 0x3F8) == 0 && !b.last_write && isa8888_pgus_get(&be, 0x85D0, ISA8888_PGUS_SET_MOUSEPORT, &w) == 0 && w == 0x3F8);
  CHECK(isa8888_pgus_set8(&be, 0x85D0, ISA8888_PGUS_SET_JOY, 1) == 0 && isa8888_pgus_get8(&be, 0x85D0, ISA8888_PGUS_SET_JOY, &st) == 0 && st == 1);

  for (k = 0; k < 2; ++k) {              /* twice: the second finds it in UART mode */
    CHECK(isa8888_mpu_open(&be, 0x8330, &m) == 0 && m.smart && m.version == 0x15 && m.revision == 1 && m.tempo == 100 && b.c.uart);
    b.c.midi_n = 0;
    CHECK(isa8888_mpu_send(&be, 0x8330, note, 3) == 0 && b.c.midi_n == 3 && !memcmp(b.c.midi, note, 3) && !b.last_write);
  }
  CHECK(isa8888_mpu_close(&be, 0x8330) == 0 && b.c.midi_n == 51 && !b.c.uart && !b.last_write);
  b.c.mpu_dead = 1; CHECK(isa8888_mpu_open(&be, 0x8330, &m) == 1);

  CHECK(isa8888_tandy_tone(&be, 0x86C0, 0x85D0, 1, 440) == 0 && b.c.psg_n == 3 && !b.last_write);
  CHECK(b.c.psg[0] == (0xA0 | (254 & 15)) && b.c.psg[1] == 254 >> 4 && b.c.psg[2] == 0xB2);
  CHECK(isa8888_tandy_tone(&be, 0x86C0, 0x85D0, 1, 0) == 0 && b.c.psg[3] == 0xBF);
  CHECK(isa8888_cms_find(&be, 0x8220) == 0 && isa8888_cms_tone(&be, 0x8220, 7, 523) == 0 && !b.last_write);
  k = 511 - b.c.saa[1][9];
  CHECK(b.c.saa[1][0x14] == 2 && b.c.saa[1][0x1C] == 1 && b.c.saa[1][1] == 0xC0 && ((13982l << (b.c.saa[1][0x10] >> 4)) / k) - 523 < 4 && ((13982l << (b.c.saa[1][0x10] >> 4)) / k) - 523 > -4);
  CHECK(isa8888_cms_tone(&be, 0x8220, 7, 0) == 0 && b.c.saa[1][0x14] == 0);
  CHECK(isa8888_opl_find(&be, 0x8788) == 0 && isa8888_opl_tone(&be, 0x8788, 440) == 0 && !b.last_write);
  k = (b.c.opl_r[0xB0] & 3) << 8 | b.c.opl_r[0xA0]; i = b.c.opl_r[0xB0] >> 2 & 7;
  CHECK((b.c.opl_r[0xB0] & 0x20) && (long)((double)k * 49716.0 / (double)(1l << (20 - i)) + 0.5) == 440);
  CHECK(isa8888_opl_tone(&be, 0x8788, 0) == 0 && !(b.c.opl_r[0xB0] & 0x20));

  CHECK(isa8888_mke_open(&be, 0x8250, ver) == 0 && !strcmp(ver, "CR-5630.75"));
  CHECK(isa8888_mke_status(&be, 0x8250, &st) == 0 && (st & ISA8888_MKE_DISC) && !(st & ISA8888_MKE_ERROR));
  CHECK(isa8888_mke_info(&be, 0x8250, &f, &l, &n) == 0 && f == 1 && l == 1 && n == 10000);
  CHECK(isa8888_mke_read(&be, 0x8250, 16, 8, buf) == 0 && !b.last_write);
  for (i = 0; i < 8 * 2048; ++i) ref[i] = pc_disc(&b.c, 16u + (uint32_t)i / 2048u, i % 2048);
  CHECK(!memcmp(buf, ref, sizeof(buf)) && !memcmp(buf + 1, "CD001", 5));
  b.c.lba = 30; b.c.left = 2; b.c.pos = 100;     /* somebody stopped in the middle */
  CHECK(isa8888_mke_open(&be, 0x8250, ver) == 0 && isa8888_mke_read(&be, 0x8250, 17, 2, buf) == 0 && buf[0] == pc_disc(&b.c, 17, 0));
  {                                      /* a disc with music: data, then two songs */
    uint32_t at, rel; uint8_t t, d, e;
    b.c.cd_n = 3; b.c.cd_start[1] = 5000; b.c.cd_start[2] = 6000; b.c.cd_start[3] = 6075; b.c.cd_audio = 6; b.c.cd_err = ISA8888_MKE_CHANGED;
    CHECK(isa8888_mke_status(&be, 0x8250, &st) == 0 && (st & ISA8888_MKE_ERROR) && !(st & ISA8888_MKE_PLAYING));
    CHECK(isa8888_mke_errors(&be, 0x8250, &e) == 0 && e == ISA8888_MKE_CHANGED && isa8888_mke_errors(&be, 0x8250, &e) == 0 && !e);
    CHECK(isa8888_mke_info(&be, 0x8250, &f, &l, &n) == 0 && f == 1 && l == 3 && n == 6075);
    CHECK(isa8888_mke_track(&be, 0x8250, 1, &at, &d) == 0 && at == 0 && d == 1);
    CHECK(isa8888_mke_track(&be, 0x8250, 3, &at, &d) == 0 && at == 6000 && d == 0 && isa8888_mke_track(&be, 0x8250, 9, &at, &d) == 1);
    CHECK(isa8888_mke_play(&be, 0x8250, 100, 200) == 1);       /* not music */
    CHECK(isa8888_mke_errors(&be, 0x8250, &e) == 0 && e == 0x0E);
    CHECK(isa8888_mke_play(&be, 0x8250, 6000, 6075) == 0);
    b.us += 400000; CHECK(isa8888_mke_where(&be, 0x8250, &t, &at, &rel) == 0 && t == 3 && at >= 6030 && at < 6034 && rel == at - 6000);
    CHECK(isa8888_mke_pause(&be, 0x8250, 0) == 0);
    b.us += 5000000; CHECK(isa8888_mke_status(&be, 0x8250, &st) == 0 && (st & ISA8888_MKE_PLAYING) && isa8888_mke_where(&be, 0x8250, &t, &rel, &n) == 0 && rel <= at + 1);
    CHECK(isa8888_mke_pause(&be, 0x8250, 1) == 0 && isa8888_mke_status(&be, 0x8250, &st) == 0 && (st & ISA8888_MKE_PLAYING));
    b.us += 1000000; CHECK(isa8888_mke_status(&be, 0x8250, &st) == 0 && !(st & ISA8888_MKE_PLAYING));   /* the song is over */
    CHECK(isa8888_mke_play(&be, 0x8250, 5000, 6000) == 0 && isa8888_mke_stop(&be, 0x8250) == 0 && isa8888_mke_status(&be, 0x8250, &st) == 0 && !(st & ISA8888_MKE_PLAYING) && !b.last_write);
  }
  b.c.cd_short = 1; CHECK(isa8888_mke_read(&be, 0x8250, 16, 4, buf) == 1);

  CHECK(isa8888_mouse_open(&be, 0x87F8, &mo) == 0 && !strcmp(mo.id, "M"));
  for (j = 0; j < 400000 && mo.packets < 20; ++j) (void)isa8888_mouse_poll(&be, 0x87F8, &mo);
  CHECK(mo.packets == 20 && mo.x == 100 && mo.y == -60 && !mo.buttons);
  CHECK(isa8888_mouse_close(&be, 0x87F8) == 0 && !b.last_write);

  /* opened again without a start of the card (2026-12-27, on the M93p: no answer), also after
     a program stopped in the middle of a command */
  b.c.cd_short = 0;
  for (j = 0; j < 7; ++j) {
    CHECK(isa8888_mke_open(&be, 0x8250, ver) == 0 && !strcmp(ver, "CR-5630.75"));
    CHECK(isa8888_mke_open(&be, 0x8250, ver) == 0);
    for (i = 0; i < j; ++i) CHECK(be.port_write(be.ctx, 0x8250, i ? 0 : 0x05) == 0 && be.port_read(be.ctx, 0x8251, buf) == 0);
    CHECK(isa8888_mke_open(&be, 0x8250, ver) == 0 && isa8888_mke_read(&be, 0x8250, 17, 1, buf) == 0 && buf[0] == pc_disc(&b.c, 17, 0));
  }
  /* an access that fails at any point stops the rest */
  be = on(&b); (void)isa8888_mke_open(&be, 0x8250, ver); all = b.n;
  for (j = 0; j < all; ++j) { be = on(&b); b.left = j; CHECK(isa8888_mke_open(&be, 0x8250, ver) == -1 && b.n == j); }
  be = on(&b); (void)isa8888_mpu_open(&be, 0x8330, &m); all = b.n;
  for (j = 0; j < all; j += 7) { be = on(&b); b.left = j; CHECK(isa8888_mpu_open(&be, 0x8330, &m) == -1 && b.n == j); }
  printf("test_pgus: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
