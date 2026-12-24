/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_floppy against the simulated FDC
   (backends/sim/isa8888_fdc_sim): whole-disk reads, the track cache, CRC
   and missing sectors, retries, rate detection, BPB adoption, the motor
   timer, a disk swap, a slow access (stop for good) and a card that is not
   set up.  The sim checks the card rules on every run (rule_breaks). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_floppy.h"
#include "../backends/sim/isa8888_fdc_sim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int verbose;
static void logf_(void *ctx, const char *m) { (void)ctx; if (verbose) printf("    | %s\n", m); }

static uint8_t *make_image(uint32_t sectors, uint32_t seed)
{
  uint8_t *p = (uint8_t *)malloc(sectors * 512u);
  uint32_t l, i;
  for (l = 0; l < sectors; ++l)
    for (i = 0; i < 512u; ++i)
      p[l * 512u + i] = (uint8_t)(l * 7u + i + seed);
  return p;
}

static void put_bpb(uint8_t *b, unsigned spt, unsigned heads, unsigned total)
{
  b[11] = 0x00; b[12] = 0x02;
  b[19] = (uint8_t)total; b[20] = (uint8_t)(total >> 8);
  b[24] = (uint8_t)spt; b[25] = 0;
  b[26] = (uint8_t)heads; b[27] = 0;
}

typedef struct rig {
  isa8888_backend be;
  isa8888_floppy *f;
  uint8_t *img;
  uint32_t sectors;
} rig;

static int rig_open(rig *r, const char *disk_geom, uint32_t sectors, const isa8888_fdc_sim_opts *extra,
                    const char *floppy_geom, unsigned retries)
{
  isa8888_fdc_sim_opts so;
  isa8888_floppy_opts fo;
  char err[160];
  memset(r, 0, sizeof(*r));
  memset(&so, 0, sizeof(so));
  if (extra)
    so = *extra;
  r->sectors = sectors;
  r->img = make_image(sectors, 0);
  if (!strcmp(disk_geom, "320k"))
    put_bpb(r->img, 8, 2, 640);
  so.data = r->img;
  so.data_len = sectors * 512u;
  so.geometry = disk_geom;
  if (isa8888_fdc_sim_open(&r->be, &so, err, sizeof(err))) {
    printf("  sim: %s\n", err);
    return -1;
  }
  memset(&fo, 0, sizeof(fo));
  fo.geometry = floppy_geom;
  fo.retries = retries;
  fo.log = logf_;
  r->f = isa8888_floppy_create(&r->be, &fo, err, sizeof(err));
  if (!r->f) {
    printf("  floppy: %s\n", err);
    return -1;
  }
  return 0;
}

static void rig_close(rig *r, int expect_breaks)
{
  isa8888_fdc_sim_stats st;
  isa8888_fdc_sim_get_stats(&r->be, &st);
  if (!expect_breaks && st.rule_breaks)
    printf("  rule break: %s\n", st.first_break);
  CHECK(expect_breaks || st.rule_breaks == 0);
  CHECK(st.accesses_after_stop == 0);
  isa8888_floppy_destroy(r->f);
  isa8888_fdc_sim_close(&r->be);
  free(r->img);
}

static void test_whole_disk(void)
{
  rig r;
  uint8_t s[512];
  uint32_t l, bad = 0;
  isa8888_floppy_stats fs;
  isa8888_fdc_sim_stats ss;
  printf("whole 360K disk, clean\n");
  if (rig_open(&r, "360k", 720, NULL, "360k", 0)) { fails++; return; }
  for (l = 0; l < 720u; ++l) {
    int rc = isa8888_floppy_read(r.f, l, s);
    if (rc != ISA8888_FLOPPY_OK || memcmp(s, r.img + l * 512u, 512) != 0)
      ++bad;
  }
  CHECK(bad == 0);
  CHECK(isa8888_floppy_read(r.f, 720, s) == ISA8888_FLOPPY_NOT_FOUND);
  isa8888_floppy_get_stats(r.f, &fs);
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(fs.track_reads == 80 && fs.track_ok == 80 && fs.cache_hits == 640);
  CHECK(fs.bringups == 1 && fs.sector_tries == 0);
  CHECK(ss.arms == 80 && ss.finishes == 80 && ss.sectors_moved == 720);
  CHECK(fs.slowest_us < 20000u);
  /* read backwards too: the head moves back */
  for (l = 720; l-- > 0;)
    if (isa8888_floppy_read(r.f, l, s) != ISA8888_FLOPPY_OK || memcmp(s, r.img + l * 512u, 512) != 0)
      ++bad;
  CHECK(bad == 0);
  rig_close(&r, 0);
}

static void test_faults(void)
{
  rig r;
  uint8_t s[512];
  isa8888_fdc_sim_opts so;
  isa8888_fdc_sim_fault fl[3];
  isa8888_floppy_stats fs;
  printf("CRC and missing sectors, retries\n");
  memset(&so, 0, sizeof(so));
  fl[0].lba = 22; fl[0].kind = ISA8888_FDC_SIM_CRC; fl[0].tries = 0;     /* C1 H0 S5: bad every time */
  fl[1].lba = 30; fl[1].kind = ISA8888_FDC_SIM_CRC; fl[1].tries = 2;     /* C1 H1 S4: good on the third try */
  fl[2].lba = 40; fl[2].kind = ISA8888_FDC_SIM_MISSING; fl[2].tries = 0; /* C2 H0 S5 */
  so.faults = fl;
  so.nfaults = 3;
  if (rig_open(&r, "360k", 720, &so, "360k", 5)) { fails++; return; }
  CHECK(isa8888_floppy_read(r.f, 18, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 18u * 512u, 512));
  CHECK(isa8888_floppy_read(r.f, 22, s) == ISA8888_FLOPPY_BAD_DATA);
  CHECK(!memcmp(s, r.img + 22u * 512u, 511) && s[511] != r.img[22u * 512u + 511u]);
  CHECK(isa8888_floppy_read(r.f, 22, s) == ISA8888_FLOPPY_BAD_DATA); /* cached as bad: no new tries */
  CHECK(isa8888_floppy_read(r.f, 23, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 23u * 512u, 512));
  CHECK(isa8888_floppy_read(r.f, 30, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 30u * 512u, 512));
  CHECK(isa8888_floppy_read(r.f, 40, s) == ISA8888_FLOPPY_NOT_FOUND);
  CHECK(isa8888_floppy_read(r.f, 39, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 39u * 512u, 512));
  CHECK(isa8888_floppy_read(r.f, 41, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 41u * 512u, 512));
  isa8888_floppy_get_stats(r.f, &fs);
  CHECK(fs.sector_bad == 1 && fs.sector_not_found == 1 && fs.track_partial == 3);
  CHECK(!isa8888_floppy_stopped(r.f));
  rig_close(&r, 0);
}

static void test_auto_1200(void)
{
  rig r;
  uint8_t s[512];
  printf("auto: a 1.2 MB disk\n");
  if (rig_open(&r, "1200k", 2400, NULL, NULL, 0)) { fails++; return; }
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img, 512));
  CHECK(isa8888_floppy_geometry(r.f)->id == ISA8888_FDC_GEOM_1200K);
  {
    isa8888_floppy_stats fs;
    isa8888_floppy_get_stats(r.f, &fs);
    CHECK(fs.sector_tries == 1); /* the 360K guess: one try after the track read */
  }
  CHECK(isa8888_floppy_read(r.f, 2399, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 2399u * 512u, 512));
  {
    /* swap to a 360K disk: flush starts the rate detection again */
    uint8_t *small = make_image(720, 5);
    CHECK(isa8888_fdc_sim_change_disk(&r.be, NULL, small, 720u * 512u, "360k") == 0);
    isa8888_floppy_flush(r.f);
    CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && !memcmp(s, small, 512));
    CHECK(isa8888_floppy_geometry(r.f)->id == ISA8888_FDC_GEOM_360K);
    CHECK(isa8888_floppy_read(r.f, 719, s) == ISA8888_FLOPPY_OK && !memcmp(s, small + 719u * 512u, 512));
    free(small);
  }
  rig_close(&r, 0);
  printf("auto: a 360K disk whose boot sector needs retries\n");
  {
    isa8888_fdc_sim_opts so;
    isa8888_fdc_sim_fault fl[1];
    memset(&so, 0, sizeof(so));
    fl[0].lba = 0; fl[0].kind = ISA8888_FDC_SIM_CRC; fl[0].tries = 3;
    so.faults = fl;
    so.nfaults = 1;
    if (rig_open(&r, "360k", 720, &so, NULL, 5)) { fails++; return; }
    CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img, 512));
    CHECK(isa8888_floppy_geometry(r.f)->id == ISA8888_FDC_GEOM_360K);
    rig_close(&r, 0);
  }
  printf("auto: a 360K disk stays 360K\n");
  if (rig_open(&r, "360k", 720, NULL, "auto", 0)) { fails++; return; }
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && isa8888_floppy_geometry(r.f)->id == ISA8888_FDC_GEOM_360K);
  rig_close(&r, 0);
}

static void test_bpb_320(void)
{
  rig r;
  uint8_t s[512];
  uint32_t l, bad = 0;
  printf("a 320K disk read as 360K, then by its BPB\n");
  if (rig_open(&r, "320k", 640, NULL, NULL, 2)) { fails++; return; }
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK);
  CHECK(isa8888_floppy_adopt_bpb(r.f, s) == 1);
  CHECK(isa8888_floppy_geometry(r.f)->id == ISA8888_FDC_GEOM_320K);
  CHECK(isa8888_floppy_adopt_bpb(r.f, s) == 0);
  for (l = 0; l < 640u; ++l)
    if (isa8888_floppy_read(r.f, l, s) != ISA8888_FLOPPY_OK || memcmp(s, r.img + l * 512u, 512) != 0)
      ++bad;
  CHECK(bad == 0);
  rig_close(&r, 0);
}

static void test_motor_and_swap(void)
{
  rig r;
  uint8_t s[512], *other;
  isa8888_floppy_stats fs;
  printf("motor off after idle, disk swap\n");
  if (rig_open(&r, "360k", 720, NULL, "360k", 0)) { fails++; return; }
  CHECK(!isa8888_floppy_cached(r.f, 5) && isa8888_floppy_cached(r.f, 720)); /* 720: past the end, no read */
  CHECK(isa8888_floppy_read(r.f, 5, s) == ISA8888_FLOPPY_OK);
  CHECK(isa8888_floppy_cached(r.f, 5) && isa8888_floppy_cached(r.f, 8) && !isa8888_floppy_cached(r.f, 9));
  isa8888_floppy_poll(r.f);
  isa8888_floppy_get_stats(r.f, &fs);
  CHECK(fs.motor_offs == 0);
  r.be.sleep_ms(r.be.ctx, 3100);
  isa8888_floppy_poll(r.f);
  isa8888_floppy_get_stats(r.f, &fs);
  CHECK(fs.motor_offs == 1);
  CHECK(!isa8888_floppy_cached(r.f, 5));
  other = make_image(720, 99);
  CHECK(isa8888_fdc_sim_change_disk(&r.be, NULL, other, 720u * 512u, "360k") == 0);
  CHECK(isa8888_floppy_read(r.f, 5, s) == ISA8888_FLOPPY_OK && !memcmp(s, other + 5u * 512u, 512));
  isa8888_floppy_get_stats(r.f, &fs);
  CHECK(fs.bringups == 1 && fs.track_reads == 2);
  /* a swap inside the motor time: flush, or the cached track is the old disk's */
  CHECK(isa8888_fdc_sim_change_disk(&r.be, NULL, r.img, 720u * 512u, "360k") == 0);
  CHECK(isa8888_floppy_read(r.f, 6, s) == ISA8888_FLOPPY_OK && !memcmp(s, other + 6u * 512u, 512));
  isa8888_floppy_flush(r.f);
  CHECK(isa8888_floppy_read(r.f, 6, s) == ISA8888_FLOPPY_OK && !memcmp(s, r.img + 6u * 512u, 512));
  free(other);
  rig_close(&r, 0);
}

static void test_slow_stop(void)
{
  rig r;
  uint8_t s[512];
  isa8888_fdc_sim_opts so;
  isa8888_fdc_sim_stats ss;
  printf("a slow access stops all card access\n");
  memset(&so, 0, sizeof(so));
  so.slow_at = 400;
  if (rig_open(&r, "360k", 720, &so, "360k", 0)) { fails++; return; }
  {
    uint32_t l;
    int rc = 0;
    for (l = 0; l < 720u && rc == 0; ++l)
      rc = isa8888_floppy_read(r.f, l, s);
    CHECK(rc == ISA8888_FLOPPY_STOPPED);
  }
  CHECK(isa8888_floppy_stopped(r.f));
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_STOPPED);
  isa8888_floppy_poll(r.f);
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(ss.stopped == 1);
  rig_close(&r, 0); /* destroy after a stop: no access (accesses_after_stop == 0) */
}

static void test_dead_card(void)
{
  rig r;
  uint8_t s[512];
  isa8888_fdc_sim_opts so;
  isa8888_fdc_sim_stats ss;
  printf("FDC not set up this boot (reads FFh)\n");
  memset(&so, 0, sizeof(so));
  so.dead = 1;
  if (rig_open(&r, "360k", 720, &so, "360k", 0)) { fails++; return; }
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_FAILED);
  CHECK(!isa8888_floppy_stopped(r.f));
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(ss.arms == 0 && ss.port_writes == 0);
  rig_close(&r, 0);
}

static void test_create_checks(void)
{
  isa8888_backend be;
  isa8888_fdc_sim_opts so;
  isa8888_floppy_opts fo;
  isa8888_floppy *f;
  uint8_t *img = make_image(720, 0);
  char err[160];
  printf("create: refuses what cannot work\n");
  memset(&so, 0, sizeof(so));
  so.data = img;
  so.data_len = 720u * 512u;
  CHECK(isa8888_fdc_sim_open(&be, &so, err, sizeof(err)) == 0);
  memset(&fo, 0, sizeof(fo));
  fo.geometry = "1440k";
  CHECK(isa8888_floppy_create(&be, &fo, err, sizeof(err)) == NULL);
  fo.geometry = NULL;
  fo.base = 0x83A0;
  CHECK(isa8888_floppy_create(&be, &fo, err, sizeof(err)) == NULL);
  fo.base = 0;
  fo.dma_channel = 1;
  CHECK(isa8888_floppy_create(&be, &fo, err, sizeof(err)) == NULL);
  fo.dma_channel = 0;
  be.ddma_arm_read = NULL;
  CHECK(isa8888_floppy_create(&be, &fo, err, sizeof(err)) == NULL);
  CHECK(strstr(err, "ISA->RAM") != NULL);
  isa8888_fdc_sim_close(&be);
  so.data_len = 1000;
  CHECK(isa8888_fdc_sim_open(&be, &so, err, sizeof(err)) != 0);
  free(img);
  f = isa8888_floppy_create(NULL, NULL, err, sizeof(err));
  CHECK(f == NULL);
}


static void test_write_disk(void)
{
  rig r;
  uint8_t *nimg, s[512], chrn[4], trk[9 * 512];
  uint32_t len = 0, l;
  unsigned c, h, passes = 0, bad = 0, i;
  const uint8_t *disk;
  isa8888_floppy_stats fs;
  isa8888_fdc_sim_stats ss;
  printf("write a whole 360K disk: format, write, read back\n");
  if (rig_open(&r, "360k", 720, NULL, "360k", 0)) { fails++; return; }
  nimg = make_image(720, 99);
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK); /* cache C0 H0 with the old data */
  CHECK(isa8888_floppy_check_writable(r.f) == ISA8888_FLOPPY_OK);
  for (c = 0; c < 40u; ++c)
    for (h = 0; h < 2u; ++h)
      if (isa8888_floppy_put_track(r.f, c, h, nimg + (c * 2u + h) * 9u * 512u,
                                   ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3, &passes) != ISA8888_FLOPPY_OK ||
          passes != 1)
        ++bad;
  CHECK(bad == 0);
  disk = isa8888_fdc_sim_disk(&r.be, &len);
  CHECK(disk && len == 720u * 512u && !memcmp(disk, nimg, len));
  /* the cached old C0 H0 was dropped: the emulator read sees the new bytes */
  CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && !memcmp(s, nimg, 512));
  for (l = 0; l < 720u; ++l)
    if (isa8888_floppy_read(r.f, l, s) != ISA8888_FLOPPY_OK || memcmp(s, nimg + l * 512u, 512))
      ++bad;
  CHECK(bad == 0);
  CHECK(isa8888_floppy_read_id(r.f, 7, 1, chrn) == ISA8888_FLOPPY_OK && chrn[0] == 7 && chrn[1] == 1 && chrn[3] == 2);
  /* format alone: the track reads back as the fill byte */
  CHECK(isa8888_floppy_format_track(r.f, 3, 0) == ISA8888_FLOPPY_OK);
  CHECK(isa8888_floppy_read_track(r.f, 3, 0, trk) == ISA8888_FLOPPY_OK);
  for (i = 0; i < sizeof(trk) && trk[i] == ISA8888_FDC_FORMAT_FILL; ++i)
    ;
  CHECK(i == sizeof(trk));
  CHECK(isa8888_floppy_put_track(r.f, 40, 0, nimg, ISA8888_FLOPPY_PUT_VERIFY, 3, NULL) == ISA8888_FLOPPY_BAD_ARG);
  isa8888_floppy_get_stats(r.f, &fs);
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(fs.formats == 81 && fs.track_writes == 80 && ss.sectors_written == 720 && fs.bringups == 1);
  CHECK(fs.slowest_us < 20000u);
  free(nimg);
  rig_close(&r, 0);
}

static void test_write_protect(void)
{
  rig r;
  isa8888_fdc_sim_opts so;
  uint8_t *nimg = make_image(720, 5);
  uint32_t len = 0;
  const uint8_t *disk;
  isa8888_fdc_sim_stats ss;
  printf("write protected disk: nothing written\n");
  memset(&so, 0, sizeof(so));
  so.write_protect = 1;
  if (rig_open(&r, "360k", 720, &so, "360k", 0)) { fails++; free(nimg); return; }
  CHECK(isa8888_floppy_check_writable(r.f) == ISA8888_FLOPPY_PROTECTED);
  CHECK(isa8888_floppy_put_track(r.f, 0, 0, nimg, ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3, NULL) ==
        ISA8888_FLOPPY_PROTECTED);
  CHECK(isa8888_floppy_write_track(r.f, 1, 1, nimg) == ISA8888_FLOPPY_PROTECTED);
  disk = isa8888_fdc_sim_disk(&r.be, &len);
  CHECK(disk && !memcmp(disk, r.img, len));
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(ss.formats == 1 && ss.sectors_written == 0 && !isa8888_floppy_stopped(r.f));
  free(nimg);
  rig_close(&r, 0);
}

static void test_write_verify(void)
{
  rig r;
  isa8888_fdc_sim_opts so;
  isa8888_fdc_sim_fault fl[2];
  uint8_t *nimg = make_image(720, 33);
  unsigned passes = 0;
  isa8888_floppy_stats fs;
  printf("read back errors: a retry that works, a worn spot that never does\n");
  memset(&so, 0, sizeof(so));
  fl[0].lba = 22; fl[0].kind = ISA8888_FDC_SIM_CRC; fl[0].tries = 0; /* C1 H0 S5: bad media */
  fl[1].lba = 30; fl[1].kind = ISA8888_FDC_SIM_CRC; fl[1].tries = 1; /* C1 H1 S4: good on the second pass */
  so.faults = fl;
  so.nfaults = 2;
  if (rig_open(&r, "360k", 720, &so, "360k", 0)) { fails++; free(nimg); return; }
  CHECK(isa8888_floppy_put_track(r.f, 1, 0, nimg + 18u * 512u, ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3,
                                 &passes) == ISA8888_FLOPPY_VERIFY && passes == 3);
  CHECK(isa8888_floppy_put_track(r.f, 1, 1, nimg + 27u * 512u, ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3,
                                 &passes) == ISA8888_FLOPPY_OK && passes == 2);
  CHECK(isa8888_floppy_put_track(r.f, 2, 0, nimg + 36u * 512u, ISA8888_FLOPPY_PUT_VERIFY, 3, &passes) == ISA8888_FLOPPY_OK &&
        passes == 1);
  isa8888_floppy_get_stats(r.f, &fs);
  CHECK(fs.recalibrates >= 2 && !isa8888_floppy_stopped(r.f));
  free(nimg);
  rig_close(&r, 0);
}

static void test_write_slow_stop(void)
{
  rig r;
  isa8888_fdc_sim_opts so;
  uint8_t *nimg = make_image(720, 1);
  printf("slow access during a write: stop for good, no finish\n");
  memset(&so, 0, sizeof(so));
  so.slow_at = 400; /* somewhere in the second or third track's write */
  if (rig_open(&r, "360k", 720, &so, "360k", 0)) { fails++; free(nimg); return; }
  CHECK(isa8888_floppy_put_track(r.f, 0, 0, nimg, ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3, NULL) ==
        ISA8888_FLOPPY_OK);
  {
    int rc = ISA8888_FLOPPY_OK;
    unsigned t;
    for (t = 1; t < 20u && rc == ISA8888_FLOPPY_OK; ++t)
      rc = isa8888_floppy_put_track(r.f, t / 2u, t % 2u, nimg, ISA8888_FLOPPY_PUT_FORMAT | ISA8888_FLOPPY_PUT_VERIFY, 3, NULL);
    CHECK(rc == ISA8888_FLOPPY_STOPPED);
  }
  CHECK(isa8888_floppy_stopped(r.f));
  CHECK(isa8888_floppy_write_track(r.f, 5, 0, nimg) == ISA8888_FLOPPY_STOPPED);
  free(nimg);
  rig_close(&r, 0);
}

static void test_write_sectors(void)
{
  rig r;
  uint8_t s[512], *nimg = make_image(720, 5);
  uint32_t len = 0, i;
  const uint8_t *disk;
  isa8888_fdc_sim_stats ss;
  printf("writing some sectors of a track, a disk of another layout, no disk\n");
  if (rig_open(&r, "360k", 720, NULL, "auto", 0)) { fails++; free(nimg); return; }
  CHECK(isa8888_floppy_write_sectors(r.f, 3, 1, 8, 3, nimg) == ISA8888_FLOPPY_BAD_ARG);
  CHECK(isa8888_floppy_write_sectors(r.f, 3, 1, 0, 1, nimg) == ISA8888_FLOPPY_BAD_ARG);
  CHECK(isa8888_floppy_read(r.f, 65, s) == ISA8888_FLOPPY_OK);          /* C3 H1 S3 cached */
  CHECK(isa8888_floppy_write_sectors(r.f, 3, 1, 3, 4, nimg) == ISA8888_FLOPPY_OK);
  CHECK(isa8888_floppy_read(r.f, 65, s) == ISA8888_FLOPPY_OK && !memcmp(s, nimg, 512)); /* not from the old cache */
  CHECK(isa8888_floppy_write_sectors(r.f, 39, 1, 9, 1, nimg + 512) == ISA8888_FLOPPY_OK);
  disk = isa8888_fdc_sim_disk(&r.be, &len);
  for (i = 0; i < 720u; ++i) {
    const uint8_t *want = i >= 65u && i < 69u ? nimg + (i - 65u) * 512u : i == 719u ? nimg + 512 : r.img + i * 512u;
    if (memcmp(disk + i * 512u, want, 512)) { CHECK(!"another sector changed"); break; }
  }
  /* a 1.2 MB disk goes in after the motor went off: the 360K write must not reach it */
  {
    uint8_t *big = make_image(2400, 9);
    r.be.sleep_ms(r.be.ctx, 3100);
    isa8888_floppy_poll(r.f);
    CHECK(isa8888_fdc_sim_change_disk(&r.be, NULL, big, 2400u * 512u, "1200k") == 0);
    CHECK(isa8888_floppy_check_disk(r.f) == ISA8888_FLOPPY_OK);
    CHECK(isa8888_floppy_write_sectors(r.f, 10, 0, 1, 1, nimg) == ISA8888_FLOPPY_NOT_FOUND);
    disk = isa8888_fdc_sim_disk(&r.be, &len);
    CHECK(len == 2400u * 512u && !memcmp(disk, big, len));
    isa8888_floppy_flush(r.f);
    CHECK(isa8888_floppy_read(r.f, 0, s) == ISA8888_FLOPPY_OK && !memcmp(s, big, 512));
    CHECK(isa8888_floppy_geometry(r.f)->sectors_per_track == 15);
    /* taken out */
    r.be.sleep_ms(r.be.ctx, 3100);
    isa8888_floppy_poll(r.f);
    isa8888_fdc_sim_eject(&r.be);
    CHECK(isa8888_floppy_check_disk(r.f) == ISA8888_FLOPPY_FAILED);
    CHECK(isa8888_floppy_check_disk(r.f) == ISA8888_FLOPPY_FAILED && !isa8888_floppy_stopped(r.f));
    CHECK(isa8888_fdc_sim_change_disk(&r.be, NULL, big, 2400u * 512u, "1200k") == 0);
    CHECK(isa8888_floppy_check_disk(r.f) == ISA8888_FLOPPY_OK);
    CHECK(isa8888_floppy_read(r.f, 100, s) == ISA8888_FLOPPY_OK && !memcmp(s, big + 51200, 512));
    CHECK(isa8888_floppy_set_layout(r.f, "360k") && !isa8888_floppy_set_layout(r.f, "nope"));
    free(big);
  }
  isa8888_fdc_sim_get_stats(&r.be, &ss);
  CHECK(ss.sectors_written == 5);
  free(nimg);
  rig_close(&r, 0);
}

int main(int argc, char **argv)
{
  verbose = argc > 1 && !strcmp(argv[1], "-v");
  test_whole_disk();
  test_faults();
  test_auto_1200();
  test_bpb_320();
  test_motor_and_swap();
  test_slow_stop();
  test_dead_card();
  test_create_checks();
  test_write_disk();
  test_write_protect();
  test_write_sectors();
  test_write_verify();
  test_write_slow_stop();
  printf("test_floppy: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
  return fails ? 1 : 0;
}
