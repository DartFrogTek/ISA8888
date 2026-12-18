/* SPDX-License-Identifier: MIT */
/*
 * A real floppy drive behind the IT8888, read sector by sector through the
 * service contract (isa8888_backend), for an emulator's disk drive: DOSBox-X
 * mounts it as A: and every DOS or BIOS read of the disk comes from the card.
 *
 * Read only.  The sequence is it8888ctl fdc-image's, proven on the card on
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

#define ISA8888_FLOPPY_OK        0
#define ISA8888_FLOPPY_BAD_DATA  1   /* CRC error on every try: out holds the last try's bytes */
#define ISA8888_FLOPPY_NOT_FOUND 2   /* no such sector (missing address mark, wrong geometry, no disk) */
#define ISA8888_FLOPPY_FAILED    3   /* FDC error (not ready, seek failed); card access goes on */
#define ISA8888_FLOPPY_STOPPED   4   /* a slow or refused card access: no more card access until power-off */
#define ISA8888_FLOPPY_BAD_ARG   5

typedef struct isa8888_floppy_opts {
  uint16_t base;             /* real FDC base, 0 = 87F0h (cfg60 = E30087F0) */
  const char *geometry;      /* NULL/"" = "360k"; 360k, 360k-250, 320k, 320k-250, 1200k */
  unsigned retries;          /* tries per sector after a failed track read, 0 = 5 */
  unsigned motor_off_ms;     /* idle time before motor off + cache drop, 0 = 3000 */
  unsigned dma_channel;      /* 0 = 2 (the PC floppy channel) */
  void (*log)(void *ctx, const char *msg);  /* optional */
  void *log_ctx;
} isa8888_floppy_opts;

typedef struct isa8888_floppy_stats {
  uint32_t sector_reads;     /* isa8888_floppy_read calls */
  uint32_t cache_hits;
  uint32_t track_reads, track_ok, track_partial, track_failed;
  uint32_t sector_tries, sector_bad, sector_not_found;
  uint32_t bringups, recalibrates, seeks, motor_offs;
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
/* Call now and then (DOSBox-X: every 100 ms): motor off and cache drop
   after motor_off_ms with no read.  No card access otherwise. */
void isa8888_floppy_poll(isa8888_floppy *f);
/* Forget the cached track and, with geometry "auto", the rate found: the
   next read reads the disk fresh (after a disk swap).  No card access. */
void isa8888_floppy_flush(isa8888_floppy *f);
/* Motor off (if card access is still allowed), then free. */
void isa8888_floppy_destroy(isa8888_floppy *f);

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
