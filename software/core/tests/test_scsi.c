/* SPDX-License-Identifier: MIT */
/* isa8888_scsi.c on a made-up card (scsi_card.h): both register layouts, lines
   held low or joined, drives that answer, stop or are not there. */
#include "../cards/isa8888_scsi.h"
#include "scsi_card.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)

typedef struct box { scsi_card c; int none, junk; long left, n; int last_write; uint64_t us; } box;
static int b_rd(void *x, uint16_t p, uint8_t *v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->last_write = 0; b->us += 2;
  *v = b->none || b->c.asleep || p < 0x8340 || p > 0x834F ? 0xFF : b->junk ? 0x20 : sc_read(&b->c, p - 0x8340);
  return 0;
}
static int b_wr(void *x, uint16_t p, uint8_t v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->last_write = 1; b->us += 2;
  sc_key(&b->c, p & 0x7FF, v);
  if (!b->none && !b->junk && !b->c.asleep && p >= 0x8340 && p <= 0x834F) sc_write(&b->c, p - 0x8340, v);
  return 0;
}
static int b_rd16(void *x, uint16_t p, uint16_t *v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->last_write = 0; b->us += 2;
  *v = b->c.asleep ? 0xFFFF : sc_read16(&b->c, p - 0x8340);
  return 0;
}
static int b_wr16(void *x, uint16_t p, uint16_t v) {
  box *b = (box *)x;
  if (b->left >= 0 && b->n >= b->left) return 1;
  ++b->n; b->last_write = 1; b->us += 2;
  if (!b->c.asleep) sc_write16(&b->c, p - 0x8340, v);
  return 0;
}
static uint64_t b_now(void *x) { return ++((box *)x)->us; }
static void b_sleep(void *x, uint32_t ms) { ((box *)x)->us += ms * 1000u; }
static isa8888_backend on(box *b) {
  isa8888_backend be;
  memset(&be, 0, sizeof(be)); memset(b, 0, sizeof(*b));
  b->left = -1; b->c.blocks = 5000;
  be.ctx = b; be.port_read = b_rd; be.port_write = b_wr; be.now_us = b_now; be.sleep_ms = b_sleep;
  return be;
}

int main(void) {
  static box b;
  static uint8_t buf[128 * 512];
  static const uint8_t inq[6] = {0x12, 0, 0, 0, 36, 0}, tur[6] = {0}, sense[6] = {3, 0, 0, 0, 18, 0}, cap[10] = {0x25};
  static const uint8_t rd10[10] = {0x28, 0, 0, 0, 0, 0, 0, 0, 128, 0}, bad_op[6] = {0x0A, 0, 0, 0, 1, 0};
  isa8888_backend be;
  isa8888_scsi s;
  isa8888_scsi_lines_report r;
  uint32_t got, i;
  uint32_t on_[ISA8888_SCSI_LINES], ln;
  uint8_t st;
  int k, j;
  long all;

  be = on(&b); b.none = 1; CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 1);
  be = on(&b); b.junk = 1; CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 1);
  for (k = 0; k < 2; ++k) {
    be = on(&b); b.c.plain400 = k; b.c.drives = 1u << 1 | 1u << 6;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && s.plain400 == k && !b.last_write);
    CHECK(isa8888_scsi_lines(&s, &r) == 0 && !r.idle && !r.dead && !b.last_write && b.c.st == SC_FREE);
    CHECK(isa8888_scsi_reset(&s) == 0 && b.c.resets && !b.last_write);
    for (j = 0; j < 7; ++j) {
      int want = j == 1 || j == 6 ? 0 : 1;
      CHECK(isa8888_scsi_cmd(&s, j, inq, 6, buf, 36, &got, &st) == want && !b.last_write);
      if (!want) CHECK(got == 36 && st == 0 && !memcmp(buf + 8, "QUANTUM FIREBALL1", 17));
    }
    CHECK(isa8888_scsi_cmd(&s, 1, tur, 6, buf, 0, &got, &st) == 0 && st == 2);
    CHECK(isa8888_scsi_cmd(&s, 1, sense, 6, buf, 18, &got, &st) == 0 && st == 0 && got == 18 && buf[2] == 6);
    CHECK(isa8888_scsi_cmd(&s, 1, tur, 6, buf, 0, &got, &st) == 0 && st == 0);
    CHECK(isa8888_scsi_cmd(&s, 1, cap, 10, buf, 8, &got, &st) == 0 && got == 8 && buf[2] == 0x13 && buf[3] == 0x87 && buf[6] == 2);
    all = b.n;
    CHECK(isa8888_scsi_cmd(&s, 1, rd10, 10, buf, sizeof(buf), &got, &st) == 0 && st == 0 && got == sizeof(buf) && !s.parity_bad);
    printf("64 KB: %ld accesses\n", b.n - all);
    for (i = 0; i < sizeof(buf) && buf[i] == sc_block(i / 512, i % 512); ++i) { }
    CHECK(i == sizeof(buf));
    /* a buffer that is too small is not written past */
    buf[100] = 0x99;
    CHECK(isa8888_scsi_cmd(&s, 1, rd10, 10, buf, 100, &got, &st) == 0 && got == 100 && buf[100] == 0x99);
    CHECK(isa8888_scsi_cmd(&s, 1, bad_op, 6, buf, 100, &got, &st) == 0 && st == 2 && got == 0);
  }
  /* writes: to a drive that can be written, that cannot, that wants too much, and none through isa8888_scsi_cmd */
  {
    static uint8_t disk[300 * 512], w[128 * 512];
    uint8_t wr[10] = {0x2A, 0, 0, 0, 0, 100, 0, 0, 128, 0};
    for (i = 0; i < sizeof(w); ++i) w[i] = (uint8_t)(i * 31 + i / 512 + 1);
    be = on(&b); b.c.drives = 2; b.c.blocks = 300; b.c.disk = disk;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
    all = b.n;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, sizeof(w), &got, &st) == 0 && st == 0 && got == sizeof(w) && !b.last_write && b.c.st == SC_FREE);
    printf("64 KB written: %ld accesses\n", b.n - all);
    CHECK(!memcmp(disk + 100 * 512, w, sizeof(w)) && !disk[100 * 512 - 1] && !disk[228 * 512]);
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, 512, &got, &st) == 2 && s.why && got == 512 && b.c.resets && b.c.st == SC_FREE);
    b.c.attention = 0; b.c.greedy = 1;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, sizeof(w), &got, &st) == 2 && s.why && got == sizeof(w));
    b.c.greedy = 0; b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, sizeof(buf), &got, &st) == 2 && s.why && got == 0);
    CHECK(isa8888_scsi_write(&s, 2, wr, 10, w, sizeof(w), &got, &st) == 1 && got == 0);
    b.c.disk = NULL; b.c.attention = 0;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, sizeof(w), &got, &st) == 0 && st == 2 && got == 0);
    CHECK(isa8888_scsi_cmd(&s, 1, sense, 6, buf, 18, &got, &st) == 0 && buf[2] == 7 && buf[12] == 0x27);
  }
  /* the same through the chip's own buffer, in both layouts */
  for (k = 0; k < 2; ++k) {
    static uint8_t disk[300 * 512], w[128 * 512];
    uint8_t wr[10] = {0x2A, 0, 0, 0, 0, 100, 0, 0, 128, 0};
    for (i = 0; i < sizeof(w); ++i) w[i] = (uint8_t)(i * 29 + i / 512 + 3);
    memset(disk, 0, sizeof(disk));
    be = on(&b); b.c.plain400 = k; b.c.drives = 2; b.c.blocks = 300; b.c.disk = disk;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && !s.fast);
    s.fast = ISA8888_SCSI_FAST_READ | ISA8888_SCSI_FAST_WRITE;
    b.c.touched = 0; b.c.attention = 0;   /* the look for the layout wrote to the other one's ports */
    CHECK(isa8888_scsi_cmd(&s, 1, inq, 6, buf, 36, &got, &st) == 0 && got == 36);
    all = b.n;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, sizeof(w), &got, &st) == 0 && st == 0 && got == sizeof(w) && !b.last_write && b.c.st == SC_FREE);
    printf("64 KB written through the buffer: %ld accesses\n", b.n - all);
    CHECK(!memcmp(disk + 100 * 512, w, sizeof(w)) && !disk[100 * 512 - 1] && !disk[228 * 512]);
    wr[0] = 0x28; memset(buf, 0, sizeof(buf));
    all = b.n;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, sizeof(buf), &got, &st) == 0 && st == 0 && got == sizeof(buf) && !s.parity_bad && !b.last_write);
    printf("64 KB read through the buffer: %ld accesses\n", b.n - all);
    CHECK(!memcmp(buf, w, sizeof(w)) && !b.c.touched && b.c.st == SC_FREE);
    /* fewer bytes than it was told, a buffer that never fills, a drive that stops, one that refuses: an end, and the next command works */
    wr[8] = 2;
    b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 4096, &got, &st) == 2 && s.why && b.c.st == SC_FREE && !b.last_write);
    wr[0] = 0x2A;
    b.c.attention = 0;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, 512, &got, &st) == 2 && s.why && b.c.st == SC_FREE);
    wr[0] = 0x28; wr[8] = 1; b.c.no_buf = 1;
    b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 2 && s.why && b.c.st == SC_FREE);
    wr[0] = 0x2A;
    b.c.attention = 0;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, 512, &got, &st) == 2 && s.why && b.c.st == SC_FREE);
    b.c.no_buf = 0; wr[0] = 0x28; b.c.hang_at = 200;
    b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 2 && s.why && b.c.st == SC_FREE);
    b.c.hang_at = 0; b.c.disk = NULL; wr[0] = 0x2A;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, 512, &got, &st) == 0 && st == 2 && got == 0);
    CHECK(isa8888_scsi_cmd(&s, 1, sense, 6, buf, 18, &got, &st) == 0 && buf[2] == 6 && buf[12] == 0x29);   /* "I was reset" comes first */
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, 512, &got, &st) == 0 && st == 2 && got == 0);
    b.c.disk = disk; wr[0] = 0x28; b.c.touched = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 0 && st == 0 && !memcmp(buf, w, 512) && !b.c.touched && !b.last_write);
    /* an access that fails ends it there */
    all = b.n;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 0);
    all = b.n - all;
    for (j = 0; j < all; ++j) {
      be = on(&b); b.c.plain400 = k; b.c.drives = 2; b.c.blocks = 300; b.c.disk = disk;
      CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
      s.fast = 3; b.left = b.n + j;
      b.c.attention = 0;        /* the look for the layout can reset the bus */
      CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == -1 && b.n == b.left);
    }
  }
  /* a DTC436: 16 bits at a time, a call before the end, off the bus after a fault until it is woken */
  {
    static uint8_t disk[300 * 512], w[128 * 512];
    uint8_t wr[10] = {0x2A, 0, 0, 0, 0, 100, 0, 0, 128, 0};
    for (i = 0; i < sizeof(w); ++i) w[i] = (uint8_t)(i * 23 + i / 512 + 7);
    be = on(&b); b.c.drives = 2; b.c.blocks = 300; b.c.disk = disk; b.c.wide = b.c.early_irq = b.c.drops = 1;
    be.port_read16 = b_rd16; be.port_write16 = b_wr16;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
    s.fast = 3; b.c.touched = 0;
    all = b.n;
    CHECK(isa8888_scsi_write(&s, 1, wr, 10, w, sizeof(w), &got, &st) == 0 && st == 0 && got == sizeof(w) && !b.last_write && !memcmp(disk + 100 * 512, w, sizeof(w)));
    printf("64 KB written 16 bits at a time: %ld accesses\n", b.n - all);
    wr[0] = 0x28; all = b.n;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, sizeof(buf), &got, &st) == 0 && st == 0 && got == sizeof(buf) && !memcmp(buf, w, sizeof(w)) && !b.c.touched);
    printf("64 KB read 16 bits at a time: %ld accesses\n", b.n - all);
    s.how = ISA8888_SCSI_RESET_FIRST;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, sizeof(buf), &got, &st) == 0 && st == 0 && !memcmp(buf, w, sizeof(w)));
    s.how = ISA8888_SCSI_BYTES;
    k = isa8888_scsi_cmd(&s, 1, wr, 10, buf, sizeof(buf), &got, &st);
    CHECK(k != 0 || memcmp(buf, w, sizeof(w)));
    s.how = 0; wr[8] = 1; b.c.no_buf = 1; b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 2 && s.n_seen && b.c.asleep);
    b.c.no_buf = 0;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 1 && isa8888_scsi_wake(&be, 0x8779, 0x8379, 0x340, 0x8340) == 0 && isa8888_scsi_open(&s, &be, 0x8340) == 0);
    s.fast = 3; b.c.attention = 0;
    CHECK(isa8888_scsi_reset(&s) == 0); b.c.attention = 0;
    CHECK(isa8888_scsi_cmd(&s, 1, wr, 10, buf, 512, &got, &st) == 0 && st == 0 && !memcmp(buf, w, 512));
  }
  /* looks that fall into a change of the bus, by hand and through the buffer */
  {
    static uint8_t disk[300 * 512], w[8 * 512];
    uint8_t c[10] = {0x2A, 0, 0, 0, 0, 9, 0, 0, 8, 0};
    for (i = 0; i < sizeof(w); ++i) w[i] = (uint8_t)(i * 11 + i / 512 + 3);
    be = on(&b); b.c.drives = 2; b.c.blocks = 300; b.c.disk = disk;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
    b.c.attention = 0; b.c.torn = 1;
    for (k = 0; k < 4; ++k) {
      s.fast = k & 1 ? 3 : 0; s.unsure = 0;
      c[0] = 0x2A;
      CHECK(isa8888_scsi_write(&s, 1, c, 10, w, sizeof(w), &got, &st) == 0 && st == 0);
      c[0] = 0x28;
      CHECK(isa8888_scsi_cmd(&s, 1, c, 10, buf, sizeof(w), &got, &st) == 0 && st == 0 && got == sizeof(w) && !memcmp(buf, w, sizeof(w)));
      CHECK(s.unsure >= 4 && s.looks[0] == 0x60);
    }
    /* the reset line in one look is no reset (2026-12-29); in two it is */
    b.c.torn_rst = 1;
    for (k = 0; k < 2; ++k) {
      s.fast = k ? 3 : 0; s.unsure = 0;
      CHECK(isa8888_scsi_cmd(&s, 1, c, 10, buf, sizeof(w), &got, &st) == 0 && st == 0 && got == sizeof(w) && !memcmp(buf, w, sizeof(w)));
      CHECK(s.unsure >= 4 && s.looks[0] == 0x80);
    }
    b.c.torn = 2;
    CHECK(isa8888_scsi_cmd(&s, 1, c, 10, buf, sizeof(w), &got, &st) == 2 && s.why && !strcmp(s.why, "somebody reset the bus"));
    b.c.torn = 1; b.c.torn_rst = 0;
    CHECK(!memcmp(disk + 9 * 512, w, sizeof(w)));
  }
  /* asleep until it gets its key, which only one of the ports 379h takes */
  be = on(&b); b.c.asleep = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 1);
  CHECK(isa8888_scsi_wake(&be, 0x8379, 0x8379, 0x340, 0x8340) == 0 && b.c.asleep);
  CHECK(isa8888_scsi_wake(&be, 0x8779, 0x8379, 0x2A0, 0x86A0) == 1 && b.c.asleep);
  CHECK(isa8888_scsi_wake(&be, 0x8779, 0x8379, 0x340, 0x8340) == 0 && !b.c.asleep && b.c.base == 0x340 && !b.last_write);
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
  /* off again: it leaves its ports to another card, and comes back when it is woken */
  CHECK(isa8888_scsi_off(&be, 0x8779, 0x8379, 0x8246) == 0 && b.c.asleep && !b.last_write);
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 1);
  CHECK(isa8888_scsi_off(&be, 0x8779, 0x8379, 0x8246) == 0 && b.c.asleep);
  CHECK(isa8888_scsi_wake(&be, 0x8779, 0x8379, 0x340, 0x8340) == 0 && !b.c.asleep && isa8888_scsi_open(&s, &be, 0x8340) == 0);
  for (k = 0; k < 7; ++k) { be = on(&b); b.left = k; CHECK(isa8888_scsi_off(&be, 0x8779, 0x8379, 0x8246) == -1 && b.n == k); }
  for (k = 0; k < 14; ++k) { be = on(&b); b.c.asleep = 1; b.left = k; CHECK(isa8888_scsi_wake(&be, 0x8779, 0x8379, 0x340, 0x8340) == -1 && b.n == k); }
  /* every line held low, and every two neighbours joined */
  for (k = 0; k < ISA8888_SCSI_LINES; ++k) {
    be = on(&b); b.c.held = 1ul << k;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
    CHECK(isa8888_scsi_lines(&s, &r) == 1 && (r.idle & 1ul << k));
    if (k + 1 >= ISA8888_SCSI_L_RST) continue;
    be = on(&b); b.c.joined = 3ul << k;
    CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0);
    CHECK(isa8888_scsi_lines(&s, &r) == 1 && !r.idle && !r.dead && r.with[k] == 2ul << k && r.with[k + 1] == 1ul << k);
  }
  be = on(&b); b.c.held = SC_BSY; b.c.drives = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 2 && s.why);
  /* a drive that stops, one that leaves, one without parity, a cut data line */
  be = on(&b); b.c.drives = 1; b.c.hang_at = 5;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 2 && s.why && b.c.resets && b.c.st == SC_FREE && !b.last_write);
  be = on(&b); b.c.drives = 1; b.c.early = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 2 && s.why);
  be = on(&b); b.c.drives = 1; b.c.no_parity = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 0 && s.parity_bad);
  be = on(&b); b.c.drives = 1; b.c.cut = SC_SEL;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 1);
  /* spikes on BSY are no answer, and a drive is still found among them */
  be = on(&b); b.c.drives = 2; b.c.spikes = 997;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 1 && s.blips > 5);
  CHECK(isa8888_scsi_cmd(&s, 1, inq, 6, buf, 36, &got, &st) == 0 && got == 36);
  CHECK(isa8888_scsi_quiet(&s, 100, on_) > 1000 && on_[ISA8888_SCSI_L_BSY] && !on_[0] && !on_[ISA8888_SCSI_L_RST]);
  be = on(&b); b.c.drives = 2;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_quiet(&s, 100, on_) > 1000 && !on_[ISA8888_SCSI_L_BSY] && !b.last_write);
  CHECK(isa8888_scsi_patterns(&s, 500, &ln) == 0 && !ln && !b.last_write && b.c.st == SC_FREE);
  b.c.held = 0x10;
  CHECK(isa8888_scsi_patterns(&s, 500, &ln) > 100 && (ln & 0x10));
  /* DB7 does not reach the drive: the identify message arrives as 00h, which ends it;
     without a message the drive works */
  be = on(&b); b.c.drives = 8; b.c.cut = 0x80;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 3, inq, 6, buf, 36, &got, &st) == 2);
  CHECK(s.n_message_out == 1 && !s.n_command && !s.n_status);
  s.no_identify = 1;
  CHECK(isa8888_scsi_cmd(&s, 3, inq, 6, buf, 36, &got, &st) == 0 && st == 0 && got == 36);
  CHECK(!s.n_message_out && s.n_command == 6 && s.n_data == 36 && s.n_status == 1 && s.n_message_in == 1);
  be = on(&b); b.c.drives = 1; b.c.again = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 2 && s.why && s.n_message_out == 9);
  /* an access that fails ends it, wherever */
  be = on(&b); b.c.drives = 1;
  CHECK(isa8888_scsi_open(&s, &be, 0x8340) == 0 && isa8888_scsi_lines(&s, &r) == 0 && isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st) == 0);
  all = b.n;
  for (k = 0; k < all; ++k) {
    int rc;
    be = on(&b); b.c.drives = 1; b.left = k;
    rc = isa8888_scsi_open(&s, &be, 0x8340);
    if (rc == 0) rc = isa8888_scsi_lines(&s, &r);
    if (rc == 0) rc = isa8888_scsi_cmd(&s, 0, inq, 6, buf, 36, &got, &st);
    CHECK(rc == -1 && b.n == k);
  }
  printf("test_scsi: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
