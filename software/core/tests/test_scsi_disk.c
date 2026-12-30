/* SPDX-License-Identifier: MIT */
/* isa8888_scsi_disk.c on a made-up card with a disk (scsi_card.h): faults that go
   away, faults that stay, data that comes back different, a card that sleeps. */
#include "../cards/isa8888_scsi_disk.h"
#include "scsi_card.h"
#include <stdio.h>

#define BLOCKS 4000u
static int bad;
static unsigned long checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); ++bad; } } while (0)

typedef struct box { scsi_card c; long left, n; int last_write; uint64_t us, free_at; } box;
static box b;
static uint8_t disk[BLOCKS * 512u], want[BLOCKS * 512u];
static isa8888_scsi_disk d;

static int spent(void) { if (b.left >= 0 && b.n >= b.left) return 1; ++b.n; b.us += 2; return 0; }
static int on_card(uint16_t p) { return !b.c.asleep && p >= 0x9340 && p <= 0x934F; }
static int b_rd(void *x, uint16_t p, uint8_t *v) { (void)x; if (spent()) return 1; b.last_write = 0; *v = on_card(p) ? sc_read(&b.c, p - 0x9340) : 0xFF; return 0; }
static int b_wr(void *x, uint16_t p, uint8_t v) {
  (void)x;
  if (spent()) return 1;
  b.last_write = 1;
  sc_key(&b.c, p & 0x7FF, v);
  if (on_card(p)) sc_write(&b.c, p - 0x9340, v);
  return 0;
}
static int b_rd16(void *x, uint16_t p, uint16_t *v) { (void)x; if (spent()) return 1; b.last_write = 0; *v = on_card(p) ? sc_read16(&b.c, p - 0x9340) : 0xFFFF; return 0; }
static int b_wr16(void *x, uint16_t p, uint16_t v) { (void)x; if (spent()) return 1; b.last_write = 1; if (on_card(p)) sc_write16(&b.c, p - 0x9340, v); return 0; }
static uint64_t b_now(void *x) { (void)x; if (b.free_at && b.us >= b.free_at) { b.c.held = 0; b.free_at = 0; b.c.no_buf = 0; } return ++b.us; }
static void b_sleep(void *x, uint32_t ms) { (void)x; b.us += ms * 1000u; }
static isa8888_backend be;

static void card(void)            /* the UDS-IS11 as it is after power-on, a disk at ID 2 */
{
  uint32_t i;
  memset(&b, 0, sizeof b);
  memset(&be, 0, sizeof be);
  b.left = -1;
  b.c.drives = 4; b.c.blocks = BLOCKS; b.c.disk = disk; b.c.asleep = 1; b.c.wide = 1; b.c.drops = 1; b.c.early_irq = 1; b.c.attention = 1;
  be.port_read = b_rd; be.port_write = b_wr; be.port_read16 = b_rd16; be.port_write16 = b_wr16;
  be.now_us = b_now; be.sleep_ms = b_sleep;
  for (i = 0; i < sizeof disk; ++i) disk[i] = want[i] = (uint8_t)(i * 7 + i / 512 * 13);
}
static int start(int id, int fast) { return isa8888_scsi_disk_open(&d, &be, 0x9340, 0x9779, 0x9379, 0x340, id, fast); }
static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

/* random reads and writes against a copy; how many calls failed */
static int mix(int turns, int writes)
{
  static uint8_t buf[70 * 512];
  int t, failed = 0;
  for (t = 0; t < turns; ++t) {
    unsigned n = rnd(3) ? 1u + rnd(8) : 1u + rnd(70), i;
    uint32_t lba = rnd(4) ? rnd(200) : rnd(BLOCKS - n);
    if (writes && rnd(3) == 0) {
      for (i = 0; i < n * 512u; ++i) buf[i] = (uint8_t)rnd(256);
      if (isa8888_scsi_disk_write(&d, lba, n, buf) == 0) memcpy(want + lba * 512u, buf, n * 512u); else ++failed;
    } else {
      memset(buf, 0xEE, sizeof buf);
      if (isa8888_scsi_disk_read(&d, lba, n, buf) == 0) CHECK(!memcmp(buf, want + lba * 512u, n * 512u)); else ++failed;
    }
    CHECK(!b.last_write);
  }
  return failed;
}
static int same(void) { return !memcmp(disk, want, sizeof disk); }

int main(void)
{
  static uint8_t buf[70 * 512];
  uint32_t first, size;
  uint8_t type;
  int k;

  /* asleep, woken; found by itself and by its ID; the buffer 16 bits at a time */
  card(); CHECK(start(-1, 1) == 0 && d.id == 2 && !strcmp(d.name, "QUANTUM FIREBALL1") && d.total == BLOCKS && d.fast == 3 && d.s.how == 0 && d.n_woken == 1);
  CHECK(mix(300, 1) == 0 && same() && !d.n_failed && !d.n_rewritten && !b.c.touched);
  printf("300 calls: %lu sectors read, %lu from the buffer, %lu written, %ld accesses\n", (unsigned long)d.n_read, (unsigned long)d.n_cached, (unsigned long)d.n_written, b.n);
  CHECK(isa8888_scsi_disk_read(&d, BLOCKS - 1, 1, buf) == 0 && isa8888_scsi_disk_read(&d, BLOCKS - 1, 2, buf) == 1 && isa8888_scsi_disk_read(&d, 0xFFFFFFFFul, 2, buf) == 1);
  CHECK(isa8888_scsi_disk_write(&d, BLOCKS, 1, buf) == 1 && same());
  card(); CHECK(start(3, 1) == 1 && d.why && start(2, 0) == 0 && !d.fast && mix(40, 1) == 0 && same());
  card(); b.c.wide = 0; be.port_read16 = NULL; CHECK(start(-1, 1) == 0 && d.fast == 3 && (d.s.how & ISA8888_SCSI_BYTES) && mix(60, 1) == 0 && same());
  card(); b.c.wide = 0; b.c.plain400 = 1; CHECK(start(-1, 1) == 0 && d.fast == 3 && mix(60, 1) == 0 && same());
  /* a buffer that never works, or gives wrong bytes: by hand, and all is right */
  card(); b.c.no_buf = 1; CHECK(start(-1, 1) == 0 && !d.fast && mix(40, 1) == 0 && same());
  card(); b.c.buf_bad = 700; CHECK(start(-1, 1) == 0 && !d.fast && mix(40, 1) == 0 && same());
  /* it goes bad later: what is written is still right */
  card(); CHECK(start(-1, 1) == 0 && d.fast == 3); b.c.buf_bad = 5000;
  for (k = 0; k < 60; ++k) { unsigned i; for (i = 0; i < 4096; ++i) buf[i] = (uint8_t)rnd(256); CHECK(isa8888_scsi_disk_write(&d, k * 8u, 8, buf) == 0 && !memcmp(disk + k * 4096, buf, 4096)); }
  CHECK(d.n_rewritten && d.fast != 3);
  /* the buffer hangs later and takes the chip off the bus: woken again, by hand */
  card(); CHECK(start(-1, 1) == 0); b.c.no_buf = 1; CHECK(mix(60, 1) == 0 && same() && !d.fast && d.n_woken >= 2);
  /* ... once: woken, and as fast as before */
  card(); CHECK(start(-1, 1) == 0); b.c.no_buf = 1; b.free_at = b.us + 100000u;
  CHECK(isa8888_scsi_disk_read(&d, 100, 70, buf) == 0 && !memcmp(buf, disk + 51200, sizeof buf) && d.fast == 3 && d.n_again);
  CHECK(mix(60, 1) == 0 && same() && d.fast == 3);
  /* somebody holds the bus: for 15 s, and the call waits it out; for good, and it is an error */
  card(); CHECK(start(-1, 1) == 0); b.c.held = SC_BSY; b.free_at = b.us + 15000000u;
  CHECK(isa8888_scsi_disk_read(&d, 100, 3, buf) == 0 && !memcmp(buf, disk + 51200, 1536) && d.fast == 3 && !d.n_failed && d.n_again);
  CHECK(mix(40, 1) == 0 && same());
  b.c.held = SC_BSY; { uint64_t t = b.us; CHECK(isa8888_scsi_disk_read(&d, 300, 3, buf) == 1 && !d.gone && b.us - t < 45000000u); }
  b.c.held = 0; CHECK(isa8888_scsi_disk_read(&d, 300, 3, buf) == 0 && !memcmp(buf, disk + 153600, 1536));
  /* the chip falls off the bus between two commands: every read gives FFh, which looks like a busy
     bus.  It is woken, not waited for.  A chip that does not come back is an error, not a crash */
  card(); CHECK(start(-1, 1) == 0); b.c.asleep = 1;
  { uint64_t t = b.us; CHECK(isa8888_scsi_disk_read(&d, 100, 3, buf) == 0 && !memcmp(buf, disk + 51200, 1536) && b.us - t < 5000000u); }
  CHECK(d.fast == 3 && d.n_lost == 1 && !d.n_failed && mix(40, 1) == 0 && same());
  b.c.asleep = 1; memset(buf, 0x5A, 1536); memset(want + 153600, 0x5A, 1536); CHECK(isa8888_scsi_disk_write(&d, 300, 3, buf) == 0 && same() && d.n_lost == 2);
  b.c.asleep = 1; d.wake = 0;
  { uint64_t t = b.us; CHECK(isa8888_scsi_disk_read(&d, 700, 3, buf) == -1 && d.gone && d.why && d.n_lost == 3 && b.us - t < 20000000u); }
  /* one write in seven refused */
  card(); CHECK(start(-1, 1) == 0); b.c.refuse = 7; CHECK(mix(100, 1) == 0 && same() && d.n_refused && d.fast == 3);
  /* a bus that is seen while it changes, spikes */
  card(); b.c.torn = 1; CHECK(start(-1, 1) == 0 && mix(60, 1) == 0 && same());
  card(); b.c.spikes = 97; CHECK(start(-1, 1) == 0 && mix(60, 1) == 0 && same());
  /* every write lost: an error, not silence */
  card(); CHECK(start(-1, 1) == 0); b.c.lose = 1; memset(buf, 0x3C, sizeof buf); CHECK(isa8888_scsi_disk_write(&d, 100, 3, buf) == 1 && d.why && d.n_failed);
  /* write-protected */
  card(); CHECK(start(-1, 1) == 0); b.c.disk = NULL; CHECK(isa8888_scsi_disk_write(&d, 100, 3, buf) == 1 && d.key == 7 && !d.gone);
  /* the disk goes away: an error; the card goes away: gone, and not one access more */
  card(); CHECK(start(-1, 1) == 0); b.c.drives = 0; CHECK(isa8888_scsi_disk_read(&d, 100, 3, buf) == 1 && !d.gone);
  b.c.drives = 4; CHECK(isa8888_scsi_disk_read(&d, 100, 3, buf) == 0 && !memcmp(buf, disk + 51200, 1536));
  for (k = 0; k < 400; k += 7) {
    long at;
    card(); b.left = k * 5;
    if (start(-1, 1) == 0) { CHECK(0); continue; }
    CHECK(d.gone); at = b.n; b.left = -1;
    CHECK(isa8888_scsi_disk_read(&d, 100, 3, buf) == -1 && isa8888_scsi_disk_write(&d, 100, 3, buf) == -1 && b.n == at && same());
  }
  card(); CHECK(start(-1, 1) == 0); b.left = b.n + 200; CHECK(isa8888_scsi_disk_write(&d, 100, 3, buf) == -1 && d.gone);
  card(); b.c.drives = 0; CHECK(start(-1, 1) == 1 && d.why && !d.gone);
  card(); b.c.asleep = 1; CHECK(isa8888_scsi_disk_open(&d, &be, 0x9340, 0, 0, 0x340, -1, 1) == 1 && d.why);

  /* partition tables */
  memset(buf, 0, 512); CHECK(isa8888_scsi_disk_partition(buf, &first, &size, &type) == 0 && !type);
  buf[510] = 0x55; buf[511] = 0xAA; CHECK(isa8888_scsi_disk_partition(buf, &first, &size, &type) == 0 && !type);
  buf[450] = 0x0C; buf[454] = 63; buf[458] = 100; CHECK(isa8888_scsi_disk_partition(buf, &first, &size, &type) == 0 && type == 0x0C);
  buf[466] = 6; buf[470] = 0x40; buf[471] = 1; buf[476] = 2; CHECK(isa8888_scsi_disk_partition(buf, &first, &size, &type) == 1 && type == 6 && first == 0x140 && size == 0x20000ul);
  buf[0] = 0xEB; buf[12] = 2; buf[16] = 2; buf[21] = 0xF8; CHECK(isa8888_scsi_disk_partition(buf, &first, &size, &type) == 2);

  if (bad) printf("scsi_disk: %d of %lu checks failed\n", bad, checks); else printf("scsi_disk: %lu checks passed\n", checks);
  return bad != 0;
}
