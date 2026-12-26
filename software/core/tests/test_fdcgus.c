/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_fdcgus: the floppy and the PicoGUS on one
   simulated bridge (backends/sim/isa8888_fdc_sim with gus_base).  The sim
   checks that the two channels are never armed together and that the last
   access before each arm and finish is a read of the right card. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_fdcgus.h"
#include "../backends/sim/isa8888_fdc_sim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SECT 720u
static uint8_t disk[SECT * 512u], img[SECT * 512u];
static int stop_after, verbose;
static int stopper(void *c) { (void)c; return stop_after && --stop_after == 0; }
static int with_third, third_n, third_wrong_at, third_fail_at;
static int third(void *c, const isa8888_backend *io)
{
  uint8_t v;
  (void)c;
  ++third_n;
  if (third_n == third_fail_at) return -1;
  if (io->port_read(io->ctx, 0x8246, &v)) return -1;
  return third_n == third_wrong_at;
}
static void logf_(void *c, const char *m) { (void)c; if (verbose) printf("    | %s\n", m); }

static int run(isa8888_fdc_sim_opts *so, isa8888_fdcgus_result *r, isa8888_fdc_sim_stats *st, char *err)
{
  static const unsigned pace[ISA8888_FDCGUS_PARTS] = {0, 50, 10, 3};
  isa8888_backend be;
  isa8888_fdcgus_opts o;
  int rc;
  char e[160];
  so->data = disk;
  so->data_len = sizeof(disk);
  if (!err) err = e;
  err[0] = 0;
  if (isa8888_fdc_sim_open(&be, so, err, 160)) { printf("  sim: %s\n", err); ++fails; return -9; }
  memset(&o, 0, sizeof(o));
  o.geometry = "360k";
  memcpy(o.pace, pace, sizeof(pace));
  o.stop = stopper;
  o.log = logf_;
  third_n = 0;
  if (with_third) o.third = third;
  memset(img, 0xEE, sizeof(img));
  rc = isa8888_fdcgus_run(&be, &o, img, r, err, 160);
  isa8888_fdc_sim_get_stats(&be, st);
  isa8888_fdc_sim_close(&be);
  if (st->rule_breaks) printf("  rule break: %s\n", st->first_break);
  CHECK(st->rule_breaks == 0);
  CHECK(st->accesses_after_stop == 0);
  return rc;
}

int main(int ac, char **av)
{
  isa8888_fdc_sim_opts so;
  isa8888_fdc_sim_stats st;
  isa8888_fdcgus_result r;
  isa8888_fdc_sim_fault crc;
  char err[160];
  uint32_t i, total, k;
  (void)av;
  verbose = ac > 1;
  for (i = 0; i < sizeof(disk); ++i) disk[i] = (uint8_t)(i / 512u * 7u + i);

  /* a clean run: the whole disk, an upload per track, groups only in parts 2-4 */
  memset(&so, 0, sizeof(so)); so.gus_base = 0x8240;
  CHECK(run(&so, &r, &st, NULL) == 0);
  CHECK(!memcmp(img, disk, sizeof(disk)));
  CHECK(st.gus_uploads == 80 && st.arms == 80 && st.finishes == 160 && !st.stopped);
  CHECK(r.part[0].groups == 0);
  CHECK(r.part[1].groups > 20 && r.part[2].groups > 3 * r.part[1].groups && r.part[3].groups > 2 * r.part[2].groups);
  for (i = 0; i < 4; ++i) CHECK(r.part[i].tracks == 20 && r.part[i].sectors_ok == 180 && r.part[i].uploads == 20 && r.part[i].short_tracks == 0);
  CHECK(st.gus_while_fdc == (r.part[1].groups + r.part[2].groups + r.part[3].groups) * 15u);
  total = st.port_reads + st.port_writes;

  /* a third card takes every second turn; its wrong bytes and a refused access count */
  with_third = 1;
  CHECK(run(&so, &r, &st, NULL) == 0 && !memcmp(img, disk, sizeof(disk)) && r.part[0].thirds == 0);
  k = r.part[1].thirds + r.part[2].thirds + r.part[3].thirds;
  i = r.part[1].groups + r.part[2].groups + r.part[3].groups;
  CHECK(k == (uint32_t)third_n && k > 100 && i - k <= 1u);
  third_wrong_at = 30;
  CHECK(run(&so, &r, &st, NULL) == 1 && r.part[1].third_bad + r.part[2].third_bad == 1);
  third_wrong_at = 0; third_fail_at = 30;
  CHECK(run(&so, &r, &st, NULL) == 2 && r.stopped && third_n == 30);
  with_third = third_fail_at = 0;

  /* a CRC error once: the track is short, the retry clears it */
  crc.lba = 400; crc.kind = ISA8888_FDC_SIM_CRC; crc.tries = 1;
  memset(&so, 0, sizeof(so)); so.gus_base = 0x8240; so.faults = &crc; so.nfaults = 1;
  CHECK(run(&so, &r, &st, NULL) == 0);
  CHECK(!memcmp(img, disk, sizeof(disk)) && r.part[2].short_tracks == 1 && r.part[2].sectors_bad == 0);

  /* a bad disk sector, a wrong PicoGUS byte, a PicoGUS with no terminal count */
  crc.tries = 0;
  CHECK(run(&so, &r, &st, NULL) == 1 && r.part[2].sectors_bad == 1 && r.part[2].sectors_ok == 179);
  memset(&so, 0, sizeof(so)); so.gus_base = 0x8240; so.gus_flip_at = 100;
  CHECK(run(&so, &r, &st, NULL) == 1 && r.part[0].upload_bad == 1);
  so.gus_flip_at = 20u * 512u + 1u; /* the first group of part 2 */
  CHECK(run(&so, &r, &st, NULL) == 1 && r.part[1].group_bad == 1 && r.part[1].upload_bad == 0);
  so.gus_flip_at = 0; so.gus_dead = 1;
  CHECK(run(&so, &r, &st, NULL) == 1 && r.part[3].upload_bad == 20 && !memcmp(img, disk, sizeof(disk)));

  /* Ctrl-C between two tracks */
  memset(&so, 0, sizeof(so)); so.gus_base = 0x8240;
  stop_after = 5;
  CHECK(run(&so, &r, &st, NULL) == 2 && r.ended && !r.stopped && st.arms == 4 && st.finishes == 8);
  stop_after = 0;

  /* one slow access anywhere: nothing reaches the card after it (checked in run) */
  for (k = 1; k <= total; k += 997u) {
    so.slow_at = k;
    CHECK(run(&so, &r, &st, NULL) == 2 && r.stopped && st.stopped);
  }
  for (k = 1; k < 40; ++k) {
    so.slow_at = k;
    CHECK(run(&so, &r, &st, NULL) == 2 && r.stopped);
  }

  /* not run at all */
  memset(&so, 0, sizeof(so));
  CHECK(run(&so, &r, &st, err) == -1 && st.port_reads == 0 && strstr(err, "PicoGUS"));
  memset(&so, 0, sizeof(so)); so.gus_base = 0x8250; /* a card at another base: 8246 answers FF */
  CHECK(run(&so, &r, &st, err) == -1 && strstr(err, "reads FF") && st.port_writes == 0);

  printf("test_fdcgus: %s\n", fails ? "FAIL" : "ok");
  return fails ? 1 : 0;
}
