/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_FDC_SIM_H
#define ISA8888_FDC_SIM_H
/* A simulated floppy controller and drive behind the bridge's backend
   interface, for isa8888_floppy with no card: the core tests, and DOSBox-X
   with `card = fdc` and `backend = sim`.  No driver, no port I/O.

   An 82077-style FDC at `base` (MSR, DOR, CCR, FIFO) with one 1.2 MB drive
   and a disk made from a raw image file (or bytes): SPECIFY, SENSE
   INTERRUPT, RECALIBRATE, SEEK, READ ID, READ DATA, WRITE DATA, FORMAT
   TRACK, SENSE DRIVE STATUS.  READ DATA moves the sectors into the host DMA
   buffer only while channel 2 is armed ISA->RAM, WRITE DATA and FORMAT take
   theirs only while it is armed RAM->ISA, as the IT8888's DDMA does.  A
   format fills the track's sectors with the fill byte (its ID table must
   name sectors 1..spt of this cylinder and head).  The disk's sector headers answer only at the
   image geometry's data rate and stepping, so a wrong guess reads as "no
   address mark" the way a real disk does.

   Time is virtual by default (sleep_ms adds to the clock, a port access
   costs 2 us), so the core's 3 s bring-up takes no wall time.  Faults to
   test the core with: sectors with a CRC error on every try or on the
   first k tries, missing sectors, one slow access (25 ms) at access N, and
   a card that answers FFh (not set up this boot).

   It also checks the core keeps the card's rules: no access after
   stop_all, no card access between an arm and the READ DATA other than
   MSR reads, and a result or MSR read as the last access before each
   finish (`rule_breaks`).

   With `gus_base` set there is also a PicoGUS on the same bridge, as far as
   isa8888_fdcgus and a game use it: status port with the timer and DMA IRQs,
   the echo at base+0Ah, GF1 registers 41h-47h, 1 MB of DRAM
   and DMA uploads on channel 1 (ddma_arm_start).  The bridge has one armed
   channel at a time: a second arm is a rule break. */
#include "../../cards/isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_fdc_sim_fault {
  uint32_t lba;      /* in the image geometry */
  unsigned kind;     /* ISA8888_FDC_SIM_CRC, _MISSING */
  unsigned tries;    /* CRC: 0 = every try fails, k = the first k tries fail */
} isa8888_fdc_sim_fault;

#define ISA8888_FDC_SIM_CRC     1u
#define ISA8888_FDC_SIM_MISSING 2u

typedef struct isa8888_fdc_sim_opts {
  uint16_t base;               /* 0 = 87F0h */
  const char *image;           /* raw image file; NULL = use `data` */
  const uint8_t *data;         /* or the image bytes (copied) */
  uint32_t data_len;
  const char *geometry;        /* the disk's layout: NULL = from the image size (368640 = 360k, 1228800 = 1200k, 327680 = 320k) */
  const isa8888_fdc_sim_fault *faults;
  unsigned nfaults;
  uint32_t slow_at;            /* 0 = never; else port access number N (from 1) takes 25 ms */
  int dead;                    /* every port read answers FFh */
  int real_time;               /* 1 = real clock and real sleeps */
  uint16_t gus_base;           /* 0 = no PicoGUS; else its base, e.g. 8240h */
  int gus_dead;                /* the PicoGUS never raises TC */
  uint32_t gus_ramp_x;         /* volume ramps take this many times as long as a GF1's (0 = 1) */
  uint32_t gus_flip_at;        /* 0 = never; else DRAM data port read number N (from 1) comes back wrong */
  int write_protect;           /* 1 = the notch is covered: WRITE DATA and FORMAT fail, ST3 bit 6 */
} isa8888_fdc_sim_opts;

typedef struct isa8888_fdc_sim_stats {
  uint32_t port_reads, port_writes;
  uint32_t resets, specifies, recals, seeks, read_ids, read_datas;
  uint32_t sectors_moved, crc_errors, not_found;
  uint32_t write_datas, formats, sectors_written, sense_drives;
  uint32_t arms, finishes;
  uint32_t gus_voices;       /* voices a game started */
  uint32_t gus_uploads, gus_accesses, gus_while_fdc; /* the last: GUS port accesses while channel 2 was armed */
  uint32_t accesses_after_stop;
  uint32_t rule_breaks;
  char first_break[128];
  int stopped;
} isa8888_fdc_sim_stats;

/* 0 on success; -1 and a reason in err (no image, unknown size). */
int isa8888_fdc_sim_open(isa8888_backend *be, const isa8888_fdc_sim_opts *o, char *err, size_t errlen);
void isa8888_fdc_sim_close(isa8888_backend *be);
void isa8888_fdc_sim_get_stats(const isa8888_backend *be, isa8888_fdc_sim_stats *st);
/* The disk's bytes now (after writes), in the image geometry; NULL if none. */
const uint8_t *isa8888_fdc_sim_disk(const isa8888_backend *be, uint32_t *len);
/* Another disk in the drive (same rules as open's image/data/geometry); the
   fault list is cleared.  0 on success. */
int isa8888_fdc_sim_change_disk(isa8888_backend *be, const char *image, const uint8_t *data, uint32_t len,
                                const char *geometry);

/* The disk taken out: a command that looks for a sector never ends, until a
   reset.  change_disk puts one in. */
void isa8888_fdc_sim_eject(isa8888_backend *be);

#ifdef __cplusplus
}
#endif
#endif
