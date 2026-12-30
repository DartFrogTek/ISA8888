/* SPDX-License-Identifier: MIT */
/* isa8888_ide_disk.c on a made-up hard disk (ide_card.h): faults that go away, faults that
   stay, data that comes back different, a card access that fails at every place. */
#include "../cards/isa8888_ide_disk.h"
#include "../cards/isa8888_part.h"
#include "ide_card.h"
#include <stdio.h>

#define BLOCKS 4000u
#define CMD 0x85E8
#define CTL 0x87EE
static int bad;
static unsigned long checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)

typedef struct box { ide_card c; long left, n; int last_write, pulled; uint64_t us; } box;
static box b;
static uint8_t disk[BLOCKS * 512u], want[BLOCKS * 512u], buf[200 * 512u];
static isa8888_ide_disk d;

static int spent(int wr) { if (b.left >= 0 && b.n >= b.left) return 1; ++b.n; b.us += 2; b.last_write = wr; return 0; }
static int reg(uint16_t p) { return p == CTL ? 8 : p >= CMD && p < CMD + 8 ? p - CMD : -1; }
static int b_rd(void *x, uint16_t p, uint8_t *v) { (void)x; if (spent(0)) return 1; CHECK(reg(p) >= 0); *v = b.pulled ? 0xFF : ide_rd(&b.c, reg(p)); return 0; }
static int b_wr(void *x, uint16_t p, uint8_t v) { (void)x; if (spent(1)) return 1; CHECK(reg(p) >= 0); if (!b.pulled) ide_wr(&b.c, reg(p), v); return 0; }
static int b_rd16(void *x, uint16_t p, uint16_t *v) { (void)x; if (spent(0)) return 1; CHECK(p == CMD); *v = b.pulled ? 0xFFFF : ide_rd16(&b.c); return 0; }
static int b_wr16(void *x, uint16_t p, uint16_t v) { (void)x; if (spent(1)) return 1; CHECK(p == CMD); if (!b.pulled) ide_wr16(&b.c, v); return 0; }
static uint64_t b_now(void *x) { (void)x; return b.us += b.pulled ? 100000 : 5; }
static void b_sleep(void *x, uint32_t ms) { (void)x; b.us += ms * 1000u; }
static isa8888_backend be = { 0 };

static int start(int k0, int k1, int want_id)
{
  uint32_t i;
  memset(&b, 0, sizeof b);
  b.left = -1; b.c.kind[0] = k0; b.c.kind[1] = k1; b.c.spin = 2; b.c.status = 0x50; b.c.disk = disk; b.c.blocks = BLOCKS;
  for (i = 0; i < sizeof disk; ++i) disk[i] = want[i] = (uint8_t)(i * 31u + (i >> 9) * 7u);
  be.port_read = b_rd; be.port_write = b_wr; be.port_read16 = b_rd16; be.port_write16 = b_wr16; be.now_us = b_now; be.sleep_ms = b_sleep;
  return isa8888_ide_disk_open(&d, &be, CMD, CTL, want_id);
}
static void fill(uint32_t lba, unsigned n, unsigned seed)
{
  uint32_t i;
  for (i = 0; i < n * 512u; ++i) { seed = seed * 1103515245u + 12345u; buf[i] = (uint8_t)(seed >> 16); }
  memcpy(want + lba * 512u, buf, n * 512u);
}
static int put(uint32_t lba, unsigned n, unsigned seed) { fill(lba, n, seed); return isa8888_ide_disk_write(&d, lba, n, buf); }

int main(void)
{
  uint32_t lba, first, size;
  uint8_t type;
  unsigned n, i;
  long all, k;
  int rc;

  CHECK(start(1, 0, -1) == 0 && d.total == BLOCKS && d.id == 0 && !strcmp(d.name, "QUANTUM FIREBALL ST3.2A") && !b.last_write);
  CHECK(start(3, 1, -1) == 0 && d.id == 1);
  CHECK(start(3, 1, 0) == 1 && strstr(d.why, "CD drive"));
  CHECK(start(0, 0, -1) == 1 && d.why && !d.gone);
  CHECK(start(1, 0, 1) == 1 && d.why);
  start(1, 0, -1); b.c.lines8 = 1; CHECK(isa8888_ide_disk_open(&d, &be, CMD, CTL, -1) == 1 && strstr(d.why, "16-bit slot"));

  /* sizes and places, and what is read ahead */
  CHECK(start(1, 0, -1) == 0);
  for (i = 0, lba = 0; i < 300; ++i) {
    n = 1 + i * 7 % 150; lba = (lba + i * 911u) % (BLOCKS - n);
    if (i & 1) { CHECK(put(lba, n, i) == 0); CHECK(!memcmp(disk, want, sizeof disk)); }
    else { CHECK(isa8888_ide_disk_read(&d, lba, n, buf) == 0); CHECK(!memcmp(buf, want + lba * 512u, n * 512u)); }
    CHECK(!b.last_write);
  }
  CHECK(!d.n_again && !d.n_rewritten && !d.n_failed && !b.c.irq_on && b.c.flushes && b.c.resets == 1);
  CHECK(put(5, 2, 9) == 0 && isa8888_ide_disk_read(&d, 6, 1, buf) == 0 && !memcmp(buf, want + 6 * 512u, 512));
  CHECK(isa8888_ide_disk_read(&d, BLOCKS - 1, 1, buf) == 0 && isa8888_ide_disk_read(&d, BLOCKS - 1, 2, buf) == 1 && isa8888_ide_disk_write(&d, BLOCKS, 1, buf) == 1);
  CHECK(!memcmp(disk, want, sizeof disk));

  /* no flush command, as on some CompactFlash cards */
  start(1, 0, -1); b.c.no_flush = 1; CHECK(put(100, 20, 1) == 0 && !d.n_again && !memcmp(disk, want, sizeof disk));
  /* errors that go away, at the first sector and later, reading and writing */
  for (i = 0; i < 8; ++i) {
    start(1, 0, -1); b.c.fail = 1 + (int)(i & 1); b.c.late = i & 2 ? 3 : 0;
    CHECK((i & 4 ? put(40, 8, i) : isa8888_ide_disk_read(&d, 40, 8, buf)) == 0 && d.n_again == b.c.resets - 1 && d.n_again && !memcmp(disk, want, sizeof disk));
    if (!(i & 4)) CHECK(!memcmp(buf, want + 40 * 512u, 8 * 512u));
  }
  /* ... and that stay: the disk goes on after them */
  start(1, 0, -1); b.c.fail = 1000;
  CHECK(isa8888_ide_disk_read(&d, 40, 8, buf) == 1 && d.key == 3 && d.n_failed == 1 && !d.gone);
  b.c.fail = 0;
  CHECK(isa8888_ide_disk_read(&d, 40, 8, buf) == 0);
  /* a bad sector is no trouble for its neighbours */
  start(1, 0, -1); b.c.bad_lba = 45;
  CHECK(isa8888_ide_disk_read(&d, 42, 2, buf) == 0 && !memcmp(buf, want + 42 * 512u, 1024) && isa8888_ide_disk_read(&d, 45, 1, buf) == 1);
  start(1, 0, -1); b.c.protect = 1;
  CHECK(put(40, 1, 1) == 1 && d.key == 7);
  /* a wrong byte on the medium is found, and written again; one that stays is an error */
  start(1, 0, -1); b.c.flip = 1; CHECK(put(40, 30, 3) == 0 && d.n_rewritten == 8 && !memcmp(disk, want, sizeof disk));
  start(1, 0, -1); b.c.flip = 1000; CHECK(put(40, 1, 3) == 1 && d.n_failed == 1);
  /* pulled out: it ends, and in a time a person waits */
  start(1, 0, -1); b.pulled = 1; { uint64_t t = b.us; CHECK(isa8888_ide_disk_read(&d, 0, 1, buf) == -1 && d.gone && b.us - t < 60000000u); }
  b.n = 0; CHECK(isa8888_ide_disk_write(&d, 0, 1, buf) == -1 && !b.n);

  /* an access that fails ends it, wherever; what is not reported as written is not trusted */
  for (all = -1, k = 0; all < 0 || k < all; k += all < 0 ? 0 : k < 300 ? 1 : 37) {
    start(1, 0, -1); b.n = 0; b.left = all < 0 ? -1 : k;
    rc = put(40, 9, 5);
    if (!rc) rc = isa8888_ide_disk_read(&d, 200, 3, buf);
    if (all < 0) { CHECK(!rc); all = b.n; continue; }
    CHECK(rc == -1 && d.gone && b.n == k && isa8888_ide_disk_read(&d, 0, 1, buf) == -1 && b.n == k);
  }

  memset(buf, 0, 512);
  CHECK(isa8888_part_find(buf, &first, &size, &type) == 0);
  buf[510] = 0x55; buf[511] = 0xAA; buf[446 + 16 + 4] = 6; buf[446 + 16 + 8] = 63; buf[446 + 16 + 13] = 9;
  CHECK(isa8888_part_find(buf, &first, &size, &type) == 1 && first == 63 && size == 0x900 && type == 6);
  printf("test_ide_disk: %s (%lu checks)\n", bad ? "FAIL" : "PASS", checks);
  return bad != 0;
}
