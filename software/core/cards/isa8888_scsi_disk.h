/* SPDX-License-Identifier: MIT */
/*
 * isa8888_scsi_disk - a hard disk on a SCSI card behind the IT8888, by sectors:
 * finds the card and the disk, reads, writes and compares.
 *
 * On top of isa8888_scsi.h, for a driver that has a disk's sectors to move (the
 * DOS driver hd8888).  What it adds: a card that sleeps is woken; a disk that says
 * "I was reset", "getting ready" or "bad transfer" is asked again; the chip's
 * 128-byte buffer is used only after its data was found equal to data read by
 * hand; and every sector written is read back and compared, because Linux knows
 * of DTC436 chips that corrupt a write now and then.
 *
 * No allocation, no globals; builds as 16-bit DOS code.  A caller's buffer must not
 * cross the end of a 16-bit segment.
 */
#ifndef ISA8888_SCSI_DISK_H
#define ISA8888_SCSI_DISK_H

#include "isa8888_scsi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_SD_LINE 8u               /* sectors read ahead, and written in one go */
#define ISA8888_SD_MAX 64u               /* sectors in one read */

typedef struct isa8888_scsi_disk {
  isa8888_scsi s;
  uint16_t port;           /* host port of the card's base */
  uint16_t wake, p379;     /* host ports of 779h and 379h, 0 = never wake it */
  uint16_t isa;            /* the base on the ISA bus */
  int id;
  char name[25];           /* maker and model */
  uint32_t total;          /* sectors of 512 bytes */
  int fast;                /* ISA8888_SCSI_FAST_*: what goes through the chip's buffer */
  int trying;
  int gone;                /* an access failed, or the chip does not come back: nothing more is sent */
  const char *why;         /* the last thing that went wrong */
  uint8_t cmd, key, asc, ascq;   /* the command it happened to; what the disk said */
  uint32_t line;           /* the sectors in buf: read last, or read back after a write */
  unsigned n_line;
  unsigned bus_faults;
  uint32_t n_read, n_cached, n_written;                 /* sectors */
  uint32_t n_again;        /* commands sent again */
  uint32_t n_refused;      /* ... because the disk reported a bad transfer */
  uint32_t n_rewritten;    /* sectors that came back different and were written again */
  uint32_t n_woken, n_failed;
  int buf_left;            /* faults in the chip's buffer until it is no longer used */
  uint32_t n_lost;         /* times the chip was off the ISA bus when a command began */
  uint8_t buf[ISA8888_SD_LINE * 512u];
} isa8888_scsi_disk;

/* `want` = the disk's SCSI ID, -1 = the first disk; `fast` = 0: never use the chip's buffer.
   Set nothing before.  0 = there, 1 = not (d->why), -1 = a card access failed. */
int isa8888_scsi_disk_open(isa8888_scsi_disk *d, const isa8888_backend *be, uint16_t port, uint16_t wake, uint16_t p379,
                           uint16_t isa_port, int want, int fast);
/* 0 = done, 1 = it cannot be read or written (d->why, d->key), -1 = the card is gone.
   A write that returns 0 was read back and is the same. */
int isa8888_scsi_disk_read(isa8888_scsi_disk *d, uint32_t lba, unsigned n, uint8_t *to);
int isa8888_scsi_disk_write(isa8888_scsi_disk *d, uint32_t lba, unsigned n, const uint8_t *from);

/* The first partition DOS can use: from sector 0 of the disk, `mbr`.  1 = found (*first, *size,
   *type), 0 = a partition table without one, 2 = this is a boot sector itself (no table) */
int isa8888_scsi_disk_partition(const uint8_t *mbr, uint32_t *first, uint32_t *size, uint8_t *type);

#ifdef __cplusplus
}
#endif
#endif
