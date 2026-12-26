/* SPDX-License-Identifier: MIT */
/*
 * isa8888_fdcgus - a floppy controller and a PicoGUS (GUS mode) on ONE
 * ISA8888, sharing its DMA: the test of it8888ctl fdc-gus-image.
 *
 * Reads a whole disk with the floppy engine (isa8888_floppy) and, between two
 * track reads, uploads a block to the PicoGUS by DMA and reads it back.  The
 * two channels are never armed together: the driver keeps one armed channel.
 *
 * The disk is split into four equal parts.  In the first the PicoGUS is left
 * alone while a track comes in.  In the others the PicoGUS is also used by
 * port I/O DURING the floppy's DMA, as a game does: one group every pace[1],
 * pace[2], pace[3] ms, slowest first.  A group is the status port, one DRAM
 * byte written and the same byte read back (15 port accesses, the last a
 * read).  No DDMA register or config access happens in there.  With opts.third
 * every second group goes to a third card instead, such as an NE2000.
 *
 * Every port access is timed.  One of 20 ms or more, or a refused one, stops
 * all card access for good (no finish: power off at the wall), as in
 * isa8888_floppy.
 *
 * The windows (cfg5C 8340h, cfg60 8240h/16, cfg64 87F0h/8), both channels in
 * the driver's allow mask and the once-per-boot card setup come before.
 */
#ifndef ISA8888_FDCGUS_H
#define ISA8888_FDCGUS_H

#include "isa8888_floppy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_FDCGUS_PARTS 4u

typedef struct isa8888_fdcgus_opts {
  uint16_t fdc_base;           /* 0 = 87F0h */
  uint16_t gus_base;           /* 0 = 8240h */
  unsigned gus_ch;             /* 0 = 1 */
  const char *geometry;        /* 360k, 1200k, ...; not "auto" */
  unsigned retries;            /* tries per sector, 0 = 5 */
  uint32_t upload_bytes;       /* 0 = 512; a multiple of 16, at most 8192 */
  unsigned pace[ISA8888_FDCGUS_PARTS]; /* ms between two groups during the floppy's DMA, 0 = none */
  int (*stop)(void *ctx);      /* optional: nonzero = end between two tracks */
  void (*log)(void *ctx, const char *msg);
  void (*detail)(void *ctx, const char *msg); /* optional: the floppy engine's lines and the step about to run */
  void *ctx;                   /* for stop, log, detail and sector */
  /* optional: each sector as it comes, in disk order, with no channel armed
     (bad: 1 = the bytes are not good).  For a caller with no room for the
     whole disk (real-mode DOS): then img may be NULL. */
  void (*sector)(void *ctx, uint32_t index, const uint8_t *data512, int bad);
  /* optional: a third card's turn, port I/O on `io` only (timed and stopped
     like the PicoGUS's; the 16-bit ports only if the backend has them), a few
     hundred us at most, the last access a read.  0 = good, 1 = a wrong byte,
     -1 = an access was refused. */
  int (*third)(void *ctx, const isa8888_backend *io);
} isa8888_fdcgus_opts;

typedef struct isa8888_fdcgus_part {
  uint32_t tracks, sectors_ok, sectors_bad;
  uint32_t short_tracks;       /* track reads that did not come in whole */
  uint32_t uploads, upload_bad; /* DMA uploads; no TC or a wrong byte in DRAM */
  uint32_t groups, group_bad;  /* PicoGUS groups during the floppy's DMA; wrong byte read back */
  uint32_t thirds, third_bad;  /* turns of opts.third during the floppy's DMA */
  uint32_t slowest_us;         /* slowest PicoGUS (or third card) access during the floppy's DMA */
} isa8888_fdcgus_part;

typedef struct isa8888_fdcgus_result {
  isa8888_fdcgus_part part[ISA8888_FDCGUS_PARTS];
  uint32_t slowest_us;         /* slowest PicoGUS access of all */
  uint32_t sectors;            /* sectors in img */
  int stopped;                 /* card access was stopped for good: power off */
  int ended;                   /* opts.stop ended it early */
} isa8888_fdcgus_result;

/* `img` holds the whole disk (sectors * 512 bytes of the geometry), or is NULL
   when opts.sector takes the sectors; bad
   sectors keep the last try's bytes or zeros.  0 = everything read and every
   byte checked; 1 = a floppy or PicoGUS error; 2 = stopped or ended early;
   -1 = not run (reason in err, no card access). */
int isa8888_fdcgus_run(const isa8888_backend *be, const isa8888_fdcgus_opts *o, uint8_t *img,
                       isa8888_fdcgus_result *res, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
