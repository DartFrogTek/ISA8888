/* SPDX-License-Identifier: MIT */
/*
 * A real floppy drive behind the IT8888, read sector by sector through the
 * service contract (isa8888_backend), for an emulator's disk drive: DOSBox-X
 * mounts it as A: and every DOS or BIOS read of the disk comes from the card.
 *
 * Reading for an emulator's drive, and (2026-12-20) the calls a tool needs
 * to write a disk: format, write, read back a track side, READ ID and the
 * write-protect check.  The read sequence is it8888ctl fdc-image's, proven on the card on
 * 2026-12-15 (DTK PII-101, TEAC FD-55GFR, 360K disk): the FDC brought up in
 * DMA mode with the DOR gate on, then for each track side one ISA->RAM DDMA
 * arm on channel 2 and READ DATA of sectors 1..EOT; a track that stops early
 * keeps the sectors before the stop and reads the rest one at a time, with
 * retries.  The last card access before each finish is a result read.
 *
 * Every port access is timed: one of 20 ms or more stops all card access for
 * good (the backend's stop_all), as it8888ctl does.  The motor goes off, and
 * the track cache is dropped, after `motor_off_ms` with no read (call
 * isa8888_floppy_poll), so a swapped disk is read fresh.
 *
 * The backend needs: port_read, port_write, now_us, sleep_ms, dma_buf_size,
 * dma_write, dma_read, dma_isa_offset, ddma_arm_read, ddma_finish.  The card
 * set-up (IT8888 init, bridge windows, cfg60 = E30087F0 for the FDC at
 * 87F0h, channel 2 in the driver's allow mask) is done before, once per boot.
 */
#ifndef ISA8888_FLOPPY_H
#define ISA8888_FLOPPY_H

#include "isa8888_bridge.h"
#include "../include/isa8888/fdc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* For a build with little memory (a resident DOS driver): ISA8888_FLOPPY_SMALL
   leaves out the log texts and put_track with its track buffer, and
   ISA8888_FLOPPY_MAX_SPT sets the largest track (default 18 sectors). */
#ifndef ISA8888_FLOPPY_MAX_SPT
#define ISA8888_FLOPPY_MAX_SPT 18u
#endif

#define ISA8888_FLOPPY_OK        0
#define ISA8888_FLOPPY_BAD_DATA  1   /* CRC error on every try: out holds the last try's bytes */
#define ISA8888_FLOPPY_NOT_FOUND 2   /* no such sector (missing address mark, wrong geometry, no disk) */
#define ISA8888_FLOPPY_FAILED    3   /* FDC error (not ready, seek failed); card access goes on */
#define ISA8888_FLOPPY_STOPPED   4   /* a slow or refused card access: no more card access until power-off */
#define ISA8888_FLOPPY_BAD_ARG   5
#define ISA8888_FLOPPY_PROTECTED 6   /* the disk is write protected (notch covered): nothing written */
#define ISA8888_FLOPPY_VERIFY    7   /* written, but the read back failed or differs */

#define ISA8888_FLOPPY_PUT_FORMAT 1u  /* put_track: FORMAT TRACK first */
#define ISA8888_FLOPPY_PUT_VERIFY 2u  /* put_track: read back and compare */

typedef struct isa8888_floppy_opts {
  uint16_t base;             /* real FDC base, 0 = 87F0h (cfg60 = E30087F0) */
  const char *geometry;      /* NULL/"" = "360k"; 360k, 360k-250, 320k, 320k-250, 1200k */
  unsigned retries;          /* tries per sector after a failed track read, 0 = 5 */
  unsigned motor_off_ms;     /* idle time before motor off + cache drop, 0 = 3000 */
  unsigned dma_channel;      /* 0 = 2 (the PC floppy channel) */
  uint32_t slow_us;          /* an access this slow stops everything, 0 = 20000.  A caller whose clock
                                also runs in interrupts, and whose backend stops by itself, sets it high */
  void (*log)(void *ctx, const char *msg);  /* optional */
  void *log_ctx;
} isa8888_floppy_opts;

typedef struct isa8888_floppy_stats {
  uint32_t sector_reads;     /* isa8888_floppy_read calls */
  uint32_t cache_hits;
  uint32_t track_reads, track_ok, track_partial, track_failed;
  uint32_t sector_tries, sector_bad, sector_not_found;
  uint32_t bringups, recalibrates, seeks, motor_offs;
  uint32_t formats, track_writes;
  uint32_t slowest_us;       /* slowest single port access */
} isa8888_floppy_stats;

typedef struct isa8888_floppy isa8888_floppy;

/* No card access: checks the options and what the backend offers.  NULL
   and a reason in err if it cannot work. */
isa8888_floppy *isa8888_floppy_create(const isa8888_backend *be, const isa8888_floppy_opts *o,
                                      char *err, size_t errlen);
/* One 512-byte sector by LBA (0-based, in the current geometry).  The first
   read brings the FDC up (about 3 s: reset, motor, two recalibrates). */
int isa8888_floppy_read(isa8888_floppy *f, uint32_t lba, uint8_t *out512);
/* 1 if isa8888_floppy_read of this sector needs no card access now (it is in
   the track cache, or not on the disk). */
int isa8888_floppy_cached(const isa8888_floppy *f, uint32_t lba);
/* Call now and then (DOSBox-X: every 100 ms): motor off and cache drop
   after motor_off_ms with no read.  No card access otherwise. */
void isa8888_floppy_poll(isa8888_floppy *f);
/* Forget the cached track and, with geometry "auto", the rate found: the
   next read reads the disk fresh (after a disk swap).  No card access. */
void isa8888_floppy_flush(isa8888_floppy *f);
/* Motor off (if card access is still allowed), then free. */
void isa8888_floppy_destroy(isa8888_floppy *f);

/* ---- writing and whole tracks (it8888ctl fdc-write-test / fdc-write-image).
   `cyl` is the logical cylinder; the geometry steps (360K: physical 2c).  A
   write fixes the geometry (no more "auto" guessing) and drops the cached
   track.  Each needs the backend's ddma_arm_write (reads: ddma_arm_read). */

/* SENSE DRIVE STATUS: OK (writable), PROTECTED, or an error code.  Brings
   the FDC up if needed. */
int isa8888_floppy_check_writable(isa8888_floppy *f);
/* READ ID on a track side, no DMA: OK and C H R N of the first header that
   came by, NOT_FOUND (no address mark: nothing readable there). */
int isa8888_floppy_read_id(isa8888_floppy *f, unsigned cyl, unsigned head, uint8_t chrn[4]);
/* FORMAT TRACK: the geometry's sectors 1..spt, N = 2, fill byte F6h. */
int isa8888_floppy_format_track(isa8888_floppy *f, unsigned cyl, unsigned head);
/* WRITE DATA of sectors 1..spt from data (spt * 512 bytes). */
int isa8888_floppy_write_track(isa8888_floppy *f, unsigned cyl, unsigned head, const uint8_t *data);
/* READ DATA of sectors 1..spt once, no retries, no cache: OK only if clean. */
int isa8888_floppy_read_track(isa8888_floppy *f, unsigned cyl, unsigned head, uint8_t *out);
/* Up to `tries` passes (1-10) of [format,] write [, read back and compare];
   a recalibrate before the last pass.  OK, VERIFY (the last pass read back
   wrong), PROTECTED, STOPPED, or another code.  *passes = passes used. */
int isa8888_floppy_put_track(isa8888_floppy *f, unsigned cyl, unsigned head, const uint8_t *data, unsigned flags,
                             unsigned tries, unsigned *passes);
/* WRITE DATA of `count` sectors from sector `sec` (1-based) on, within one track
   side.  A READ ID first when the head just got there: a disk with another
   layout is not written. */
int isa8888_floppy_write_sectors(isa8888_floppy *f, unsigned cyl, unsigned head, unsigned sec, unsigned count,
                                 const uint8_t *data);
/* Is a disk turning in the drive?  With the motor on: OK, nothing asked.
   After a pause: motor on, then READ ID.  OK (a disk, readable or not), FAILED
   (no disk: about 1.5 s after the motor is up) or STOPPED. */
int isa8888_floppy_check_disk(isa8888_floppy *f);
/* Set the layout (after BIOS calls that name one, before a format).  1 = known. */
int isa8888_floppy_set_layout(isa8888_floppy *f, const char *geometry);
/* The result bytes of the last DMA command or READ ID (n = how many came). */
void isa8888_floppy_last_result(const isa8888_floppy *f, uint8_t res[7], int *n);

const isa8888_fdc_geometry *isa8888_floppy_geometry(const isa8888_floppy *f);
/* After the boot sector was read: if its BPB names another layout at the
   same data rate (320K disk read as 360K), switch to it.  1 if switched. */
int isa8888_floppy_adopt_bpb(isa8888_floppy *f, const uint8_t *boot512);
int isa8888_floppy_stopped(const isa8888_floppy *f);
void isa8888_floppy_get_stats(const isa8888_floppy *f, isa8888_floppy_stats *st);

#ifdef __cplusplus
}
#endif
#endif
